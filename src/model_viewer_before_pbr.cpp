#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

namespace {
constexpr int WINDOW_W = 1280;
constexpr int WINDOW_H = 720;
constexpr int HAND_PORT = 5005;
constexpr int CAMERA_PORT = 5006;
constexpr const char* LAMP_PATH = "assets/models/lamp.glb";

const char* backgroundVS = R"(
#version 460 core
layout(location=0) in vec2 p;
layout(location=1) in vec2 uv;
out vec2 Tex;
void main(){ Tex=uv; gl_Position=vec4(p,0.0,1.0); }
)";
const char* backgroundFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform sampler2D frameTex;
void main(){ Frag=texture(frameTex,Tex); }
)";
const char* modelVS = R"(
#version 460 core
layout(location=0) in vec3 p;
layout(location=1) in vec3 n;
uniform mat4 model, view, projection;
out vec3 N; out vec3 P;
void main(){
 vec4 world=model*vec4(p,1.0); P=world.xyz;
 N=mat3(transpose(inverse(model)))*n;
 gl_Position=projection*view*world;
}
)";
const char* modelFS = R"(
#version 460 core
in vec3 N; in vec3 P; out vec4 Frag;
uniform vec3 lightPos; uniform vec3 cameraPos;
void main(){
 vec3 Nn=normalize(N);
 vec3 L=normalize(lightPos-P);
 vec3 V=normalize(cameraPos-P);
 vec3 H=normalize(L+V);
 float NdotL=max(dot(Nn,L),0.0);
 float NdotV=max(dot(Nn,V),0.001);
 float NdotH=max(dot(Nn,H),0.0);
 float VdotH=max(dot(V,H),0.0);
 // Gold-like metallic response with a broad, physically-inspired highlight.
 const vec3 albedo=vec3(0.72,0.39,0.095);
 const float metallic=0.88;
 const float roughness=0.27;
 float a=roughness*roughness;
 float a2=a*a;
 float denom=NdotH*NdotH*(a2-1.0)+1.0;
 float D=a2/max(3.14159265*denom*denom,0.0001);
 float k=(roughness+1.0)*(roughness+1.0)/8.0;
 float Gv=NdotV/(NdotV*(1.0-k)+k);
 float Gl=NdotL/(NdotL*(1.0-k)+k);
 vec3 F0=mix(vec3(0.04),albedo,metallic);
 vec3 F=F0+(1.0-F0)*pow(1.0-VdotH,5.0);
 vec3 specular=(D*Gv*Gl*F)/max(4.0*NdotV*NdotL,0.001);
 vec3 diffuse=(1.0-F)*(1.0-metallic)*albedo/3.14159265;
 vec3 ambient=albedo*(0.16+0.10*max(Nn.y,0.0));
 vec3 keyLight=vec3(5.0,4.2,3.2);
 vec3 color=ambient+(diffuse+specular)*keyLight*NdotL;
 // A restrained rim light keeps the silhouette readable against the camera.
 float rim=pow(1.0-NdotV,3.0);
 color+=vec3(0.95,0.56,0.20)*rim*0.22;
 color=color/(color+vec3(1.0));
 color=pow(color,vec3(1.0/2.2));
 Frag=vec4(color,1.0);
}
)";
const char* flatVS = R"(
#version 460 core
layout(location=0) in vec2 p;
uniform vec2 offset; uniform vec2 size;
void main(){ vec2 q=p*size+offset; gl_Position=vec4(q,0.0,1.0); }
)";
const char* flatFS = R"(
#version 460 core
out vec4 Frag; uniform vec4 color;
void main(){ Frag=color; }
)";

GLuint compileShader(GLenum type, const char* src) {
    GLuint s=glCreateShader(type); glShaderSource(s,1,&src,nullptr); glCompileShader(s);
    GLint ok=0; glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok){ char log[2048]; glGetShaderInfoLog(s,2048,nullptr,log); std::cerr<<log<<"\n"; }
    return s;
}
GLuint makeProgram(const char* vs,const char* fs){
    GLuint v=compileShader(GL_VERTEX_SHADER,vs), f=compileShader(GL_FRAGMENT_SHADER,fs);
    GLuint p=glCreateProgram(); glAttachShader(p,v); glAttachShader(p,f); glLinkProgram(p);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){ char log[2048]; glGetProgramInfoLog(p,2048,nullptr,log); std::cerr<<log<<"\n"; }
    return p;
}

struct CameraFrame { std::vector<unsigned char> bytes; };
std::mutex frameMutex;
CameraFrame latestFrame;
std::atomic<bool> running{true};
std::atomic<int> cameraListenFd{-1};
std::atomic<int> cameraClientFd{-1};

bool recvAll(int fd, void* data, size_t n) {
    auto* p=static_cast<unsigned char*>(data);
    size_t got=0;
    while(got<n && running){
        ssize_t r=recv(fd,p+got,n-got,0);
        if(r<=0) return false;
        got+=static_cast<size_t>(r);
    }
    return got==n;
}
void cameraServer(){
    int server=socket(AF_INET,SOCK_STREAM,0);
    if(server<0){ std::cerr<<"Camera TCP socket creation failed\n"; return; }
    cameraListenFd.store(server);
    int yes=1; setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_port=htons(CAMERA_PORT);
    addr.sin_addr.s_addr=INADDR_ANY;
    if(bind(server,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0 ||
       listen(server,1)<0){ std::cerr<<"Camera TCP server failed on "<<CAMERA_PORT<<"\n"; close(server); cameraListenFd.store(-1); return; }
    std::cout<<"Waiting for phone video on TCP "<<CAMERA_PORT<<"...\n";
    while(running){
        int client=accept(server,nullptr,nullptr);
        if(client<0){ if(!running) break; continue; }
        cameraClientFd.store(client);
        std::cout<<"Phone video connected.\n";
        while(running){
            uint32_t netLen=0;
            if(!recvAll(client,&netLen,4)) break;
            uint32_t len=ntohl(netLen);
            if(len==0 || len>8*1024*1024) break;
            std::vector<unsigned char> data(len);
            if(!recvAll(client,data.data(),len)) break;
            { std::lock_guard<std::mutex> lock(frameMutex); latestFrame.bytes=std::move(data); }
        }
        cameraClientFd.store(-1);
        close(client);
        if(running) std::cout<<"Phone video disconnected; waiting for reconnect.\n";
    }
    cameraListenFd.store(-1);
    close(server);
}

struct Hand {
    bool present=false;
    float x=0.5f, y=0.5f;
    bool pinch=false, snap=false;
    float roll=0.0f;
    float tiltX=0.0f, tiltY=0.0f;
};
std::mutex handMutex;
Hand hands[2];
std::atomic<int> handSocketFd{-1};

// H2PK packet: 4-byte magic, 4-byte sequence, then two 256-byte records.
// Each record: 4 flag bytes (present, pinch, snap, reserved) + 21 xyz float32
// landmarks (little-endian), for a total datagram size of 520 bytes.
static bool decodeH2PKHand(const unsigned char* record, Hand& out) {
    out = Hand{};
    out.present = record[0] != 0;
    out.pinch = record[1] != 0;
    out.snap = record[2] != 0;
    if (!out.present) return true;

    float lm[21][3]{};
    std::memcpy(lm, record + 4, sizeof(lm));
    constexpr int palmIds[] = {0, 5, 9, 13, 17};
    for (int id : palmIds) {
        out.x += lm[id][0] / 5.0f;
        out.y += lm[id][1] / 5.0f;
    }
    // The initial defaults are 0.5, so remove their contribution.
    out.x -= 0.5f;
    out.y -= 0.5f;
    out.x = std::clamp(out.x, 0.0f, 1.0f);
    out.y = std::clamp(out.y, 0.0f, 1.0f);

    // Palm orientation from wrist -> middle MCP, and hand-plane tilt.
    const float dx = lm[9][0] - lm[0][0];
    const float dy = lm[9][1] - lm[0][1];
    out.roll = std::atan2(dy, dx) + 1.57079632679f;
    out.tiltX = std::clamp((lm[5][2] + lm[17][2]) * 2.0f, -1.0f, 1.0f);
    out.tiltY = std::clamp((lm[5][0] - lm[17][0]) * 2.0f, -1.0f, 1.0f);
    return true;
}

void handServer() {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        std::cerr << "Could not create hand UDP socket\n";
        return;
    }
    handSocketFd.store(fd);
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    timeval timeout{};
    timeout.tv_usec = 150000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HAND_PORT);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "Could not bind UDP " << HAND_PORT << "\n";
        close(fd);
        handSocketFd.store(-1);
        return;
    }
    std::cout << "H2PK two-hand receiver listening on UDP " << HAND_PORT << "\n";

    unsigned char packet[1024];
    while (running) {
        const ssize_t n = recvfrom(fd, packet, sizeof(packet), 0, nullptr, nullptr);
        if (n < 0) {
            if (!running) break;
            continue; // timeout or transient receive error
        }
        if (n != 520 || std::memcmp(packet, "H2PK", 4) != 0) continue;

        Hand decoded[2];
        decodeH2PKHand(packet + 8, decoded[0]);
        decodeH2PKHand(packet + 8 + 256, decoded[1]);
        {
            std::lock_guard<std::mutex> lock(handMutex);
            hands[0] = decoded[0];
            hands[1] = decoded[1];
        }
    }
    close(fd);
    handSocketFd.store(-1);
}

struct Mesh { GLuint vao=0,vbo=0; GLsizei count=0; };
std::vector<Mesh> meshes;
glm::vec3 modelCenter(0.0f);
float modelScale=1.0f;
bool loadLamp(){
    Assimp::Importer importer;
    const aiScene* scene=importer.ReadFile(LAMP_PATH,
        aiProcess_Triangulate|aiProcess_GenSmoothNormals|aiProcess_JoinIdenticalVertices|aiProcess_PreTransformVertices);
    if(!scene || !scene->mRootNode){ std::cerr<<"Could not load "<<LAMP_PATH<<": "<<importer.GetErrorString()<<"\n"; return false; }
    glm::vec3 lo(1e9f),hi(-1e9f);
    for(unsigned m=0;m<scene->mNumMeshes;++m){
        aiMesh* src=scene->mMeshes[m];
        std::vector<float> v; v.reserve(src->mNumFaces*9*6);
        for(unsigned f=0;f<src->mNumFaces;++f){
            const aiFace& face=src->mFaces[f];
            for(unsigned k=0;k<face.mNumIndices;++k){
                unsigned i=face.mIndices[k]; aiVector3D a=src->mVertices[i];
                aiVector3D n=src->HasNormals()?src->mNormals[i]:aiVector3D(0,1,0);
                lo=glm::min(lo,glm::vec3(a.x,a.y,a.z)); hi=glm::max(hi,glm::vec3(a.x,a.y,a.z));
                v.insert(v.end(),{a.x,a.y,a.z,n.x,n.y,n.z});
            }
        }
        Mesh mesh; glGenVertexArrays(1,&mesh.vao); glGenBuffers(1,&mesh.vbo);
        glBindVertexArray(mesh.vao); glBindBuffer(GL_ARRAY_BUFFER,mesh.vbo);
        glBufferData(GL_ARRAY_BUFFER,v.size()*sizeof(float),v.data(),GL_STATIC_DRAW);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,6*sizeof(float),(void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,6*sizeof(float),(void*)(3*sizeof(float)));
        mesh.count=static_cast<GLsizei>(v.size()/6); meshes.push_back(mesh);
    }
    modelCenter=(lo+hi)*0.5f;
    float extent=std::max({hi.x-lo.x,hi.y-lo.y,hi.z-lo.z});
    modelScale=extent>0.0001f?1.15f/extent:1.0f;
    std::cout<<"Loaded lamp: "<<meshes.size()<<" mesh(es), normalized scale "<<modelScale<<"\n";
    return !meshes.empty();
}

GLuint bgProgram=0,modelProgram=0,flatProgram=0,bgTexture=0,bgVao=0,bgVbo=0,flatVao=0,flatVbo=0;
void initQuad(){
    float bg[]={-1,-1,0,1, 1,-1,1,1, 1,1,1,0, -1,-1,0,1, 1,1,1,0, -1,1,0,0};
    glGenVertexArrays(1,&bgVao); glGenBuffers(1,&bgVbo);
    glBindVertexArray(bgVao); glBindBuffer(GL_ARRAY_BUFFER,bgVbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof(bg),bg,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)(2*sizeof(float)));
    float q[]={0,0, 1,0, 1,1, 0,1};
    glGenVertexArrays(1,&flatVao); glGenBuffers(1,&flatVbo);
    glBindVertexArray(flatVao); glBindBuffer(GL_ARRAY_BUFFER,flatVbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof(q),q,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,2*sizeof(float),(void*)0);
    glGenTextures(1,&bgTexture); glBindTexture(GL_TEXTURE_2D,bgTexture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
}
void rect(float x,float y,float w,float h,glm::vec4 color){
    glUseProgram(flatProgram);
    glUniform2f(glGetUniformLocation(flatProgram,"offset"),x,y);
    glUniform2f(glGetUniformLocation(flatProgram,"size"),w,h);
    glUniform4fv(glGetUniformLocation(flatProgram,"color"),1,glm::value_ptr(color));
    glBindVertexArray(flatVao); glDrawArrays(GL_TRIANGLE_FAN,0,4);
}
// Compact 5x7 glyphs for the labels on the two clickable wish cards.
const std::array<std::array<const char*,7>,10> digits={{
{{"01110","10001","10011","10101","11001","10001","01110"}},
{{"00100","01100","00100","00100","00100","00100","01110"}},
{{"01110","10001","00001","00010","00100","01000","11111"}},
{{"11110","00001","00001","01110","00001","00001","11110"}},
{{"00010","00110","01010","10010","11111","00010","00010"}},
{{"11111","10000","10000","11110","00001","00001","11110"}},
{{"01110","10000","10000","11110","10001","10001","01110"}},
{{"11111","00001","00010","00100","01000","01000","01000"}},
{{"01110","10001","10001","01110","10001","10001","01110"}},
{{"01110","10001","10001","01111","00001","00001","01110"}}
}};
void drawDigit(int d,float x,float y,float s,glm::vec4 c){
    if(d<0||d>9)return;
    for(int r=0;r<7;++r) for(int col=0;col<5;++col)
        if(digits[d][r][col]=='1') rect(x+col*s,y-r*s,s*.8f,s*.8f,c);
}

enum class Stage { WaitingForSnap, Smoke, Lamp, Choices, Chosen };
Stage stage=Stage::WaitingForSnap;
auto stageStart=std::chrono::steady_clock::now();
glm::vec2 lampScreen(.5f,.55f);
glm::vec2 lampPos(0.0f,0.0f);
float lampAngle=0.0f,lampScale=1.0f;
float lampPitch=0.0f,lampYaw=0.0f;
bool wasPinching[2]={false,false};
bool wasNear[2]={false,false};
float previousX[2]={0.0f,0.0f};
int rubReversals[2]={0,0};
int rubDirection[2]={0,0};
std::chrono::steady_clock::time_point rubStart[2];
std::string chosenWish;

glm::vec2 toNdc(const Hand& h){ return {h.x*2.0f-1.0f,1.0f-h.y*2.0f}; }
float secondsSince(std::chrono::steady_clock::time_point t){
    return std::chrono::duration<float>(std::chrono::steady_clock::now()-t).count();
}
void drawSmoke(float time){
    // Animated rising smoke puffs, rendered as translucent circles.
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    for(int i=0;i<34;++i){
        float phase=std::fmod(time*0.72f+i*0.137f,1.0f);
        float x=lampScreen.x + std::sin(time*2.1f+i*1.7f)*(.025f+phase*.055f);
        float y=lampScreen.y - phase*.30f;
        float radius=.012f+phase*.035f;
        glm::vec4 c(.82f,.86f,.91f,(1.0f-phase)*.24f);
        // Draw a low-poly circular puff.
        for(int k=0;k<14;++k){
            float a=k*6.2831853f/14.0f;
            rect((x-.5f*radius)+std::cos(a)*radius*.5f,
                 (y-.5f*radius)+std::sin(a)*radius*.5f,
                 radius*.5f,radius*.5f,c);
        }
    }
    glDisable(GL_BLEND);
}
void drawChoices(){
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    rect(-.84f,-.72f,1.68f,.48f,glm::vec4(.035f,.025f,.06f,.88f));
    rect(-.77f,-.65f,.70f,.34f,glm::vec4(.35f,.19f,.08f,.96f));
    rect(.07f,-.65f,.70f,.34f,glm::vec4(.12f,.20f,.34f,.96f));
    drawDigit(1,-.46f,-.48f,.018f,glm::vec4(1,.91f,.72f,1));
    drawDigit(2,.38f,-.48f,.018f,glm::vec4(.88f,.94f,1,1));
    glDisable(GL_BLEND);
}
}

int main(){
    if(!glfwInit()){ std::cerr<<"GLFW init failed\n"; return 1; }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,4); glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,6);
    glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    GLFWwindow* window=glfwCreateWindow(WINDOW_W,WINDOW_H,"The Wish Gone Wrong — AR Lamp",nullptr,nullptr);
    if(!window){ glfwTerminate(); return 1; }
    glfwMakeContextCurrent(window); glfwSwapInterval(1);
    if(!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)){ std::cerr<<"GLAD init failed\n"; return 1; }
    glViewport(0,0,WINDOW_W,WINDOW_H); glEnable(GL_DEPTH_TEST);
    bgProgram=makeProgram(backgroundVS,backgroundFS);
    modelProgram=makeProgram(modelVS,modelFS);
    flatProgram=makeProgram(flatVS,flatFS);
    initQuad();
    if(!loadLamp()){
        std::cerr<<"Place your original lamp at assets/models/lamp.glb before running.\n";
        glfwTerminate(); return 2;
    }
    std::thread cameraThread(cameraServer),handThread(handServer);

    glm::mat4 view=glm::lookAt(glm::vec3(0,0,3.2f),glm::vec3(0,0,0),glm::vec3(0,1,0));
    glm::mat4 projection=glm::perspective(glm::radians(45.0f),
        float(WINDOW_W)/float(WINDOW_H),.05f,50.0f);
    GLuint currentW=0,currentH=0;
    bool cameraReady=false;
    auto lastTime=std::chrono::steady_clock::now();

    while(!glfwWindowShouldClose(window)){
        glfwPollEvents();
        auto now=std::chrono::steady_clock::now();
        float dt=std::chrono::duration<float>(now-lastTime).count(); lastTime=now;
        Hand h[2]; { std::lock_guard<std::mutex> lock(handMutex); h[0]=hands[0]; h[1]=hands[1]; }

        std::vector<unsigned char> jpg;
        { std::lock_guard<std::mutex> lock(frameMutex); jpg=latestFrame.bytes; }
        if(!jpg.empty()){
            int w=0,hh=0,channels=0;
            unsigned char* pixels=stbi_load_from_memory(jpg.data(),(int)jpg.size(),&w,&hh,&channels,3);
            if(pixels){
                glBindTexture(GL_TEXTURE_2D,bgTexture);
                if((GLuint)w!=currentW||(GLuint)hh!=currentH){
                    glTexImage2D(GL_TEXTURE_2D,0,GL_RGB,w,hh,0,GL_RGB,GL_UNSIGNED_BYTE,pixels);
                    currentW=w; currentH=hh;
                }else glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,hh,GL_RGB,GL_UNSIGNED_BYTE,pixels);
                stbi_image_free(pixels); cameraReady=true;
            }
        }

        // Trigger sequence: snap -> smoke for 1.25 s -> lamp.
        if(stage==Stage::WaitingForSnap && (h[0].snap||h[1].snap)){
            stage=Stage::Smoke; stageStart=now; lampScreen={.5f,.56f};
        }
        if(stage==Stage::Smoke && secondsSince(stageStart)>1.25f){
            stage=Stage::Lamp; stageStart=now;
        }

        // Pinch to grab. One hand moves the lamp; two pinches rotate and scale it.
        if(stage==Stage::Lamp || stage==Stage::Choices){
            int grab=-1;
            for(int i=0;i<2;++i) if(h[i].present && h[i].pinch) grab=i;
            if(grab>=0 && stage==Stage::Lamp){
                glm::vec2 p=toNdc(h[grab]);
                const float follow=1.0f-std::exp(-dt*11.0f);
                lampPos.x=glm::mix(lampPos.x,p.x*1.55f,follow);
                lampPos.y=glm::mix(lampPos.y,p.y*1.05f,follow);
                lampScreen={h[grab].x,h[grab].y};
                if(!(h[0].present&&h[1].present&&h[0].pinch&&h[1].pinch)){
                    const float targetRoll=h[grab].roll;
                    lampAngle += (targetRoll-lampAngle)*std::min(1.0f,dt*6.0f);
                    lampPitch += (h[grab].tiltX-lampPitch)*std::min(1.0f,dt*4.0f);
                    lampYaw += (h[grab].tiltY-lampYaw)*std::min(1.0f,dt*4.0f);
                }
            }
            if(h[0].present&&h[1].present&&h[0].pinch&&h[1].pinch&&stage==Stage::Lamp){
                float dx=h[1].x-h[0].x,dy=h[1].y-h[0].y;
                const float targetAngle=std::atan2(dy,dx);
                const float targetScale=std::clamp(std::sqrt(dx*dx+dy*dy)*2.0f,.65f,1.65f);
                lampAngle += (targetAngle-lampAngle)*std::min(1.0f,dt*9.0f);
                lampScale += (targetScale-lampScale)*std::min(1.0f,dt*7.0f);
                const float targetPitch=(h[0].tiltX+h[1].tiltX)*0.45f;
                const float targetYaw=(h[0].tiltY+h[1].tiltY)*0.45f;
                lampPitch += (targetPitch-lampPitch)*std::min(1.0f,dt*5.0f);
                lampYaw += (targetYaw-lampYaw)*std::min(1.0f,dt*5.0f);
            }

            // Rub gesture: move an open hand back-and-forth close to the lamp.
            for(int i=0;i<2;++i){
                if(!h[i].present || h[i].pinch){ rubDirection[i]=0; continue; }
                float sx=lampPos.x/3.1f+.5f, sy=.5f-lampPos.y/2.1f;
                float dx=h[i].x-sx,dy=h[i].y-sy;
                bool near=std::sqrt(dx*dx+dy*dy)<.24f;
                if(near){
                    float delta=h[i].x-previousX[i];
                    int dir=(delta>.012f)?1:((delta<-.012f)?-1:0);
                    if(dir && rubDirection[i] && dir!=rubDirection[i]){
                        if(secondsSince(rubStart[i])>2.4f){ rubReversals[i]=0; rubStart[i]=now; }
                        ++rubReversals[i];
                        if(rubReversals[i]>=4 && stage==Stage::Lamp){
                            stage=Stage::Choices; stageStart=now; rubReversals[i]=0;
                        }
                    }
                    if(dir) rubDirection[i]=dir;
                }else{ rubReversals[i]=0; rubDirection[i]=0; rubStart[i]=now; }
                previousX[i]=h[i].x;
            }
        }

        // Pinch on either card to select it.
        if(stage==Stage::Choices){
            for(int i=0;i<2;++i){
                bool rising=h[i].present&&h[i].pinch&&!wasPinching[i];
                if(rising){
                    if(h[i].x>.12f&&h[i].x<.48f&&h[i].y>.62f&&h[i].y<.88f){
                        chosenWish="WISH 1"; stage=Stage::Chosen;
                    }else if(h[i].x>.52f&&h[i].x<.88f&&h[i].y>.62f&&h[i].y<.88f){
                        chosenWish="WISH 2"; stage=Stage::Chosen;
                    }
                }
            }
        }
        for(int i=0;i<2;++i) wasPinching[i]=h[i].present&&h[i].pinch;

        glClearColor(.02f,.015f,.03f,1); glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);

        // Camera background.
        if(cameraReady){
            glDisable(GL_DEPTH_TEST); glUseProgram(bgProgram);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,bgTexture);
            glUniform1i(glGetUniformLocation(bgProgram,"frameTex"),0);
            glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
            glEnable(GL_DEPTH_TEST);
        }

        if(stage==Stage::Smoke){
            glDisable(GL_DEPTH_TEST); drawSmoke(secondsSince(stageStart)); glEnable(GL_DEPTH_TEST);
        }
        if(stage==Stage::Lamp||stage==Stage::Choices||stage==Stage::Chosen){
            glm::mat4 model(1.0f);
            model=glm::translate(model,glm::vec3(lampPos.x,lampPos.y,0.0f));
            model=glm::rotate(model,lampAngle,glm::vec3(0,0,1));
            model=glm::rotate(model,lampYaw*0.65f,glm::vec3(0,1,0));
            model=glm::rotate(model,lampPitch*0.65f,glm::vec3(1,0,0));
            model=glm::rotate(model,glm::radians(-12.0f),glm::vec3(0,1,0));
            model=glm::scale(model,glm::vec3(modelScale*.80f*lampScale));
            model=glm::translate(model,-modelCenter);
            glUseProgram(modelProgram);
            glUniformMatrix4fv(glGetUniformLocation(modelProgram,"model"),1,GL_FALSE,glm::value_ptr(model));
            glUniformMatrix4fv(glGetUniformLocation(modelProgram,"view"),1,GL_FALSE,glm::value_ptr(view));
            glUniformMatrix4fv(glGetUniformLocation(modelProgram,"projection"),1,GL_FALSE,glm::value_ptr(projection));
            glUniform3f(glGetUniformLocation(modelProgram,"lightPos"),1.5f,2.5f,3.0f);
            glUniform3f(glGetUniformLocation(modelProgram,"cameraPos"),0,0,3.2f);
            for(const Mesh& mesh:meshes){ glBindVertexArray(mesh.vao); glDrawArrays(GL_TRIANGLES,0,mesh.count); }
        }

        if(stage==Stage::Choices||stage==Stage::Chosen){
            glDisable(GL_DEPTH_TEST); drawChoices();
            // Cursor dots show the two independently tracked hands.
            for(int i=0;i<2;++i) if(h[i].present){
                float x=h[i].x*2-1, y=1-h[i].y*2;
                rect(x-.012f,y-.012f,.024f,.024f,
                     h[i].pinch?glm::vec4(1,.82f,.3f,1):glm::vec4(.2f,.9f,1,1));
            }
            glEnable(GL_DEPTH_TEST);
        }

        if(stage==Stage::WaitingForSnap){
            glfwSetWindowTitle(window,"The Wish Gone Wrong | Show both hands and SNAP (thumb + middle finger)");
        }else if(stage==Stage::Smoke){
            glfwSetWindowTitle(window,"The Wish Gone Wrong | A wish is materializing...");
        }else if(stage==Stage::Lamp){
            glfwSetWindowTitle(window,"The Wish Gone Wrong | Pinch to grab, move to rotate, rub near the lamp");
        }else if(stage==Stage::Choices){
            glfwSetWindowTitle(window,"The Wish Gone Wrong | Pinch option 1 or 2");
        }else{
            glfwSetWindowTitle(window,chosenWish.c_str());
        }

        glfwSwapBuffers(window);
    }

    running=false;
    const int clientFd=cameraClientFd.load();
    if(clientFd>=0) shutdown(clientFd,SHUT_RDWR);
    const int listenFd=cameraListenFd.load();
    if(listenFd>=0) shutdown(listenFd,SHUT_RDWR);
    const int hfd=handSocketFd.load();
    if(hfd>=0) shutdown(hfd,SHUT_RDWR);
    if(cameraThread.joinable()) cameraThread.join();
    if(handThread.joinable()) handThread.join();
    for(const Mesh& mesh:meshes){ glDeleteVertexArrays(1,&mesh.vao); glDeleteBuffers(1,&mesh.vbo); }
    glDeleteTextures(1,&bgTexture);
    glDeleteVertexArrays(1,&bgVao); glDeleteBuffers(1,&bgVbo);
    glDeleteVertexArrays(1,&flatVao); glDeleteBuffers(1,&flatVbo);
    glDeleteProgram(bgProgram); glDeleteProgram(modelProgram); glDeleteProgram(flatProgram);
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
