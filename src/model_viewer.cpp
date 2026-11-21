// The Wish Gone Wrong - AR lamp renderer
//
// Visual-realism pass. Networking (camera TCP 5006, H2PK hands UDP 5005), gesture
// logic and the stage machine are unchanged from the previous working version.
//
// New in the renderer:
//   * Full glTF metal/rough material: base color, metallic-roughness, normal,
//     occlusion, emissive, alpha mask/blend, double-sided shading.
//   * Procedural studio HDR environment baked at startup into an irradiance map,
//     a roughness-prefiltered reflection cubemap and a split-sum BRDF LUT (IBL).
//   * Multi-scatter energy compensation + specular occlusion.
//   * Soft PCF shadow map from the key light (self-shadowing) and a ground
//     shadow-catcher that only darkens the camera feed (ready for the ArUco plane).
//   * ACES tone mapping with exposure, 4x MSAA, anisotropic filtering.
//   * Optional light estimation: lamp tint/brightness follows the camera feed.
//
// Debug keys: SPACE summon lamp, T turntable, L light estimation, S shadows,
//             G ground shadow, UP/DOWN exposure.

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#if __has_include(<assimp/GltfMaterial.h>)
#include <assimp/GltfMaterial.h>
#endif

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
#include <unordered_map>

#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

namespace {
constexpr int WINDOW_W = 1280;
constexpr int WINDOW_H = 720;
constexpr int HAND_PORT = 5005;
constexpr int CAMERA_PORT = 5006;
constexpr const char* LAMP_PATH = "assets/models/lamp.glb";

// Rendering quality knobs.
constexpr int SHADOW_SIZE = 2048;
constexpr int ENV_SIZE = 256;
constexpr int IRR_SIZE = 32;
constexpr int PREF_SIZE = 128;
constexpr int PREF_LEVELS = 6;
constexpr int BRDF_SIZE = 256;

// Light directions point TOWARD the light (world space, camera looks down -Z).
const glm::vec3 KEY_DIR  = glm::normalize(glm::vec3(-0.70f, 0.55f, 0.40f));
const glm::vec3 FILL_DIR = glm::normalize(glm::vec3(0.85f, 0.25f, 0.45f));
const glm::vec3 RIM_DIR  = glm::normalize(glm::vec3(0.25f, 0.45f, -0.85f));

const char* kVer = "#version 460 core\n";

// ---------------------------------------------------------------- shaders ---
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
layout(location=0) in vec3 aPos;
layout(location=1) in vec3 aNormal;
layout(location=2) in vec2 aUV;
layout(location=3) in vec3 aTangent;
layout(location=4) in vec3 aBitangent;
uniform mat4 model, view, projection;
out vec3 FragPos;
out vec2 UV;
out mat3 TBN;
void main(){
    vec4 world = model * vec4(aPos, 1.0);
    FragPos = world.xyz;
    UV = vec2(aUV.x, 1.0 - aUV.y);
    mat3 normalMatrix = mat3(transpose(inverse(model)));
    vec3 N = normalize(normalMatrix * aNormal);
    vec3 T = normalize(mat3(model) * aTangent);
    T = normalize(T - dot(T, N) * N);
    vec3 B0 = normalize(mat3(model) * aBitangent);
    vec3 B = normalize(cross(N, T)) * sign(dot(cross(N, T), B0));
    TBN = mat3(T, B, N);
    gl_Position = projection * view * world;
}
)";

// Shared by the lamp and the ground shadow catcher.
const char* shadowGLSL = R"(
uniform sampler2DShadow shadowMap;
uniform mat4 lightVP;
uniform float shadowTexel;       // 1 / shadow map size (uv space)
uniform float shadowWorldTexel;  // world-space size of one shadow texel
// Returns the lit fraction in [0,1] (1 = fully lit).
float shadowTerm(vec3 P, vec3 Ng, vec3 L){
    float cosT = clamp(dot(Ng, L), 0.0, 1.0);
    vec3 pos = P + Ng * (shadowWorldTexel * (1.5 + 3.0 * (1.0 - cosT)));
    vec4 lp = lightVP * vec4(pos, 1.0);
    vec3 c = lp.xyz / lp.w * 0.5 + 0.5;
    if(c.z >= 1.0 || c.x < 0.0 || c.x > 1.0 || c.y < 0.0 || c.y > 1.0) return 1.0;
    float sum = 0.0;
    for(int x = -2; x <= 2; ++x)
        for(int y = -2; y <= 2; ++y){
            vec2 o = vec2(float(x), float(y)) * shadowTexel * 1.5;
            sum += texture(shadowMap, vec3(c.xy + o, c.z - 0.0006));
        }
    return sum / 25.0;
}
)";

const char* modelFSBody = R"(
in vec3 FragPos;
in vec2 UV;
in mat3 TBN;
out vec4 Frag;

uniform sampler2D baseColorMap;          // unit 0 (sRGB)
uniform sampler2D metallicRoughnessMap;  // unit 1
uniform sampler2D normalMap;             // unit 2
uniform sampler2D occlusionMap;          // unit 3
uniform sampler2D emissiveMap;           // unit 4 (sRGB)
uniform samplerCube irradianceMap;       // unit 5
uniform samplerCube prefilterMap;        // unit 6
uniform sampler2D brdfLUT;               // unit 7

uniform bool hasBaseColor, hasMetallicRoughness, hasNormal, hasOcclusion, hasEmissive;
uniform bool occlusionInMR;
uniform vec4 baseColorFactor;
uniform float metallicFactor, roughnessFactor, normalScale, occlusionStrength;
uniform vec3 emissiveFactor;
uniform int alphaMode;       // 0 opaque, 1 mask, 2 blend
uniform float alphaCutoff;

uniform vec3 cameraPos;
uniform vec3 keyDir, keyColor, fillDir, fillColor, rimDir, rimColor;
uniform bool shadowsOn;
uniform vec3 envTint;
uniform float envIntensity;
uniform float exposure;
uniform float prefilterMaxLod;

const float PI = 3.14159265359;

float DistributionGGX(vec3 N, vec3 H, float roughness){
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N,H),0.0);
    float d = NdotH*NdotH*(a2-1.0)+1.0;
    return a2 / max(PI*d*d, 0.0001);
}
float GeometrySchlickGGX(float NdotV, float roughness){
    float r = roughness + 1.0;
    float k = (r*r)/8.0;
    return NdotV / max(NdotV*(1.0-k)+k,0.0001);
}
float GeometrySmith(float NdotV, float NdotL, float roughness){
    return GeometrySchlickGGX(NdotV,roughness) * GeometrySchlickGGX(NdotL,roughness);
}
vec3 fresnelSchlick(float cosTheta, vec3 F0){
    return F0 + (1.0-F0)*pow(clamp(1.0-cosTheta,0.0,1.0),5.0);
}
vec3 fresnelSchlickRoughness(float cosTheta, vec3 F0, float roughness){
    return F0 + (max(vec3(1.0-roughness),F0)-F0)*pow(clamp(1.0-cosTheta,0.0,1.0),5.0);
}
vec3 directLight(vec3 N, vec3 V, vec3 albedo, float metallic, float roughness,
                 vec3 F0, vec3 L, vec3 radiance){
    float NdotL = max(dot(N,L),0.0);
    if(NdotL <= 0.0) return vec3(0.0);
    float NdotV = max(dot(N,V),0.001);
    vec3 H = normalize(V+L);
    float D = DistributionGGX(N,H,roughness);
    float G = GeometrySmith(NdotV,NdotL,roughness);
    vec3 F = fresnelSchlick(max(dot(H,V),0.0),F0);
    vec3 spec = (D*G*F)/max(4.0*NdotV*NdotL,0.001);
    vec3 kd = (vec3(1.0)-F)*(1.0-metallic);
    return (kd*albedo/PI + spec)*radiance*NdotL;
}
vec3 ACESFilm(vec3 x){
    const float a=2.51, b=0.03, c=2.43, d=0.59, e=0.14;
    return clamp((x*(a*x+b))/(x*(c*x+d)+e),0.0,1.0);
}

void main(){
    vec4 base = (hasBaseColor ? texture(baseColorMap,UV) : vec4(1.0)) * baseColorFactor;
    if(alphaMode == 1 && base.a < alphaCutoff) discard;
    vec3 albedo = max(base.rgb, vec3(0.0));   // sRGB texture -> already linear

    float metallic = metallicFactor;
    float roughness = roughnessFactor;
    if(hasMetallicRoughness){
        vec4 mr = texture(metallicRoughnessMap,UV);
        roughness *= mr.g;
        metallic  *= mr.b;
    }
    metallic = clamp(metallic,0.0,1.0);
    roughness = clamp(roughness,0.045,1.0);

    float ao = 1.0;
    if(hasOcclusion){
        float o = occlusionInMR ? texture(metallicRoughnessMap,UV).r : texture(occlusionMap,UV).r;
        ao = 1.0 + occlusionStrength*(o-1.0);
    }

    mat3 tbn = TBN;
    if(!gl_FrontFacing) tbn = mat3(-TBN[0], -TBN[1], -TBN[2]);
    vec3 Ng = normalize(tbn[2]);
    vec3 N = Ng;
    if(hasNormal){
        vec3 mapN = texture(normalMap,UV).xyz*2.0-1.0;
        mapN.xy *= normalScale;
        N = normalize(tbn*mapN);
    }
    vec3 V = normalize(cameraPos-FragPos);
    float NdotV = max(dot(N,V),0.0);
    vec3 F0 = mix(vec3(0.04),albedo,metallic);

    // Direct lights: shadowed key, plus fill and rim for crisp highlights.
    float lit = shadowsOn ? shadowTerm(FragPos, Ng, keyDir) : 1.0;
    vec3 color = vec3(0.0);
    color += directLight(N,V,albedo,metallic,roughness,F0,keyDir, keyColor*lit);
    color += directLight(N,V,albedo,metallic,roughness,F0,fillDir,fillColor);
    color += directLight(N,V,albedo,metallic,roughness,F0,rimDir, rimColor);

    // Image-based lighting (split-sum) with multi-scatter compensation.
    vec3 irr  = texture(irradianceMap,N).rgb * envTint * envIntensity;
    vec3 R    = reflect(-V,N);
    vec3 pref = textureLod(prefilterMap,R,roughness*prefilterMaxLod).rgb * envTint * envIntensity;
    vec2 brdf = texture(brdfLUT,vec2(max(NdotV,0.001),roughness)).rg;
    vec3 FssEss = F0*brdf.x + brdf.y;
    float Ems = 1.0 - (brdf.x + brdf.y);
    vec3 Favg = F0 + (1.0-F0)/21.0;
    vec3 FmsEms = Ems*FssEss*Favg/(1.0-Favg*Ems);
    vec3 kD = albedo*max(vec3(1.0)-FssEss-FmsEms,vec3(0.0))*(1.0-metallic);
    float specAO = clamp(pow(NdotV+ao, exp2(-16.0*roughness-1.0)) - 1.0 + ao, 0.0, 1.0);
    color += kD*irr*ao + pref*(FssEss+FmsEms)*specAO;

    if(hasEmissive) color += texture(emissiveMap,UV).rgb*emissiveFactor;
    else            color += emissiveFactor;

    color = ACESFilm(color*exposure);
    color = pow(max(color,vec3(0.0)),vec3(1.0/2.2));
    Frag = vec4(color, alphaMode==2 ? base.a : 1.0);
}
)";

const char* depthVS = R"(
#version 460 core
layout(location=0) in vec3 aPos;
uniform mat4 lightVP, model;
void main(){ gl_Position = lightVP * model * vec4(aPos,1.0); }
)";
const char* depthFS = R"(
#version 460 core
void main(){}
)";

const char* floorVS = R"(
#version 460 core
uniform mat4 viewProj;
uniform vec3 center;
uniform float halfSize;
out vec3 WPos;
void main(){
    vec2 c = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0 - 1.0;
    WPos = center + vec3(c.x*halfSize, 0.0, c.y*halfSize);
    gl_Position = viewProj * vec4(WPos, 1.0);
}
)";
const char* floorFSBody = R"(
in vec3 WPos;
out vec4 Frag;
uniform vec3 keyDir;
uniform vec3 center;
uniform float radius;
uniform float strength;
void main(){
    float lit = shadowTerm(WPos, vec3(0.0,1.0,0.0), keyDir);
    vec2 d = (WPos.xz - center.xz) / radius;
    float fade = 1.0 - smoothstep(1.8, 3.4, length(d));
    float blob = exp(-dot(d,d)*1.6);
    float a = clamp((1.0-lit)*strength + blob*0.30, 0.0, 0.8) * fade;
    Frag = vec4(0.015, 0.012, 0.010, a);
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

// ---- IBL baking shaders (run once at startup) ----
const char* fullscreenVS = R"(
void main(){
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    gl_Position = vec4(p*2.0-1.0, 0.0, 1.0);
}
)";
const char* iblMath = R"(
const float PI = 3.14159265359;
float radicalInverse(uint bits){
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}
vec2 hammersley(uint i, uint n){ return vec2(float(i)/float(n), radicalInverse(i)); }
vec3 importanceGGX(vec2 Xi, vec3 N, float rough){
    float a = rough*rough;
    float phi = 2.0*PI*Xi.x;
    float cosT = sqrt((1.0-Xi.y)/(1.0+(a*a-1.0)*Xi.y));
    float sinT = sqrt(max(1.0-cosT*cosT,0.0));
    vec3 H = vec3(cos(phi)*sinT, sin(phi)*sinT, cosT);
    vec3 up = abs(N.z) < 0.999 ? vec3(0,0,1) : vec3(1,0,0);
    vec3 T = normalize(cross(up,N));
    vec3 B = cross(N,T);
    return normalize(T*H.x + B*H.y + N*H.z);
}
float distGGX(float NdotH, float rough){
    float a = rough*rough, a2 = a*a;
    float d = NdotH*NdotH*(a2-1.0)+1.0;
    return a2/(PI*d*d);
}
)";
const char* cubeCommon = R"(
uniform int face;
uniform float targetSize;
vec3 faceDir(vec2 uv){
    if(face==0) return vec3( 1.0,-uv.y,-uv.x);
    if(face==1) return vec3(-1.0,-uv.y, uv.x);
    if(face==2) return vec3( uv.x, 1.0, uv.y);
    if(face==3) return vec3( uv.x,-1.0,-uv.y);
    if(face==4) return vec3( uv.x,-uv.y, 1.0);
    return vec3(-uv.x,-uv.y,-1.0);
}
vec3 currentDir(){ return normalize(faceDir(gl_FragCoord.xy/targetSize*2.0-1.0)); }
out vec4 Frag;
)";
// A neutral photo-studio: dim gradient room plus four soft boxes (HDR).
const char* envFS = R"(
uniform vec3 keyDir, fillDir, rimDir;
float softbox(vec3 d, vec3 c, vec3 upHint, vec2 ext, float soft){
    float k = dot(d,c);
    if(k <= 0.05) return 0.0;
    vec3 p = d/k;
    vec3 r = normalize(cross(upHint,c));
    vec3 u = cross(c,r);
    vec2 q = abs(vec2(dot(p,r),dot(p,u)));
    vec2 m = 1.0 - smoothstep(ext-soft, ext+soft, q);
    return m.x*m.y*smoothstep(0.05,0.25,k);
}
void main(){
    vec3 d = currentDir();
    vec3 sky = mix(vec3(0.16,0.17,0.19), vec3(0.42,0.47,0.56), smoothstep(-0.05,0.95,d.y));
    vec3 ground = mix(vec3(0.07,0.06,0.05), vec3(0.16,0.14,0.12), smoothstep(-1.0,0.0,d.y));
    vec3 c = mix(ground, sky, smoothstep(-0.10,0.10,d.y));
    c += vec3(10.0,9.0,7.6) * softbox(d,keyDir, vec3(0,1,0),vec2(0.60,0.80),0.15);
    c += vec3(2.6,3.4,5.0)  * softbox(d,fillDir,vec3(0,1,0),vec2(0.20,0.90),0.08);
    c += vec3(5.5,5.2,4.8)  * softbox(d,vec3(0,1,0),vec3(0,0,1),vec2(0.70,0.70),0.20);
    c += vec3(4.0,3.6,3.2)  * softbox(d,rimDir,vec3(0,1,0),vec2(0.35,0.70),0.10);
    Frag = vec4(c,1.0);
}
)";
const char* irradianceFS = R"(
uniform samplerCube envMap;
void main(){
    vec3 N = currentDir();
    vec3 up = abs(N.y) < 0.999 ? vec3(0,1,0) : vec3(0,0,1);
    vec3 right = normalize(cross(up,N));
    up = cross(N,right);
    vec3 sum = vec3(0.0);
    float n = 0.0;
    const float delta = 0.05;
    for(float phi = 0.0; phi < 2.0*PI; phi += delta){
        for(float theta = 0.0; theta < 0.5*PI; theta += delta){
            vec3 ts = vec3(sin(theta)*cos(phi), sin(theta)*sin(phi), cos(theta));
            vec3 s = ts.x*right + ts.y*up + ts.z*N;
            sum += textureLod(envMap,s,2.0).rgb * cos(theta)*sin(theta);
            n += 1.0;
        }
    }
    Frag = vec4(PI*sum/n, 1.0);
}
)";
const char* prefilterFS = R"(
uniform samplerCube envMap;
uniform float roughness;
uniform float envRes;
void main(){
    vec3 N = currentDir();
    if(roughness < 0.001){ Frag = vec4(textureLod(envMap,N,0.0).rgb,1.0); return; }
    vec3 V = N;
    const uint SAMPLES = 1024u;
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    for(uint i = 0u; i < SAMPLES; ++i){
        vec2 Xi = hammersley(i,SAMPLES);
        vec3 H = importanceGGX(Xi,N,roughness);
        vec3 L = normalize(2.0*dot(V,H)*H - V);
        float NdotL = dot(N,L);
        if(NdotL > 0.0){
            float NdotH = max(dot(N,H),0.0);
            float HdotV = max(dot(H,V),0.0);
            float pdf = distGGX(NdotH,roughness)*NdotH/(4.0*HdotV) + 0.0001;
            float saTexel = 4.0*PI/(6.0*envRes*envRes);
            float saSample = 1.0/(float(SAMPLES)*pdf + 0.0001);
            float mip = max(0.5*log2(saSample/saTexel) + 2.0, 0.0);
            sum += textureLod(envMap,L,mip).rgb*NdotL;
            wsum += NdotL;
        }
    }
    Frag = vec4(sum/max(wsum,0.0001), 1.0);
}
)";
const char* brdfFS = R"(
uniform float targetSize;
out vec4 Frag;
void main(){
    vec2 uv = gl_FragCoord.xy/targetSize;
    float NdotV = max(uv.x,0.001);
    float rough = max(uv.y,0.001);
    vec3 V = vec3(sqrt(1.0-NdotV*NdotV),0.0,NdotV);
    vec3 N = vec3(0,0,1);
    float A = 0.0, B = 0.0;
    const uint SAMPLES = 1024u;
    for(uint i = 0u; i < SAMPLES; ++i){
        vec2 Xi = hammersley(i,SAMPLES);
        vec3 H = importanceGGX(Xi,N,rough);
        vec3 L = normalize(2.0*dot(V,H)*H - V);
        float NdotL = max(L.z,0.0);
        float NdotH = max(H.z,0.0);
        float VdotH = max(dot(V,H),0.0);
        if(NdotL > 0.0){
            float k = rough*rough*0.5;
            float gv = NdotV/(NdotV*(1.0-k)+k);
            float gl = NdotL/(NdotL*(1.0-k)+k);
            float G_Vis = gv*gl*VdotH/(NdotH*NdotV);
            float Fc = pow(1.0-VdotH,5.0);
            A += (1.0-Fc)*G_Vis;
            B += Fc*G_Vis;
        }
    }
    Frag = vec4(A/float(SAMPLES), B/float(SAMPLES), 0.0, 1.0);
}
)";

// ---------------------------------------------------------- GL utilities ---
GLuint compileShader(GLenum type, const char* src) {
    GLuint s=glCreateShader(type); glShaderSource(s,1,&src,nullptr); glCompileShader(s);
    GLint ok=0; glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok){ char log[4096]; glGetShaderInfoLog(s,4096,nullptr,log); std::cerr<<"Shader compile error:\n"<<log<<"\n"; }
    return s;
}
GLuint makeProgram(const std::string& vs,const std::string& fs){
    GLuint v=compileShader(GL_VERTEX_SHADER,vs.c_str()), f=compileShader(GL_FRAGMENT_SHADER,fs.c_str());
    GLuint p=glCreateProgram(); glAttachShader(p,v); glAttachShader(p,f); glLinkProgram(p);
    glDeleteShader(v); glDeleteShader(f);
    GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){ char log[4096]; glGetProgramInfoLog(p,4096,nullptr,log); std::cerr<<"Program link error:\n"<<log<<"\n"; }
    return p;
}
// Program with a uniform-location cache.
struct Prog {
    GLuint id=0;
    std::unordered_map<std::string,GLint> cache;
    GLint operator()(const char* name){
        auto it=cache.find(name);
        if(it!=cache.end()) return it->second;
        GLint l=glGetUniformLocation(id,name); cache.emplace(name,l); return l;
    }
};

// ---------------------------------------------------------------- network ---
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

// ------------------------------------------------------------ model loading ---
struct Mesh {
    GLuint vao=0, vbo=0;
    GLsizei count=0;
    GLuint baseColorTexture=0, metallicRoughnessTexture=0, normalTexture=0,
           occlusionTexture=0, emissiveTexture=0;
    bool hasBaseColor=false, hasMetallicRoughness=false, hasNormal=false,
         hasOcclusion=false, hasEmissive=false, occlusionInMR=false;
    glm::vec4 baseColorFactor{1.0f};
    glm::vec3 emissiveFactor{0.0f};
    float metallicFactor=1.0f, roughnessFactor=1.0f;
    float normalScale=1.0f, occlusionStrength=1.0f;
    int alphaMode=0;          // 0 opaque, 1 mask, 2 blend
    float alphaCutoff=0.5f;
};
std::vector<Mesh> meshes;
std::vector<GLuint> ownedMaterialTextures;
std::unordered_map<std::string,GLuint> textureCache;
glm::vec3 modelCenter(0.0f), modelLo(0.0f), modelHi(0.0f);
float modelScale=1.0f;
float gMaxAniso=0.0f;

GLuint uploadEmbeddedTexture(const aiScene* scene, const aiString& path, bool srgb){
    const std::string key=std::string(path.C_Str())+(srgb?"#srgb":"#linear");
    auto cached=textureCache.find(key);
    if(cached!=textureCache.end()) return cached->second;
    const aiTexture* embedded=scene->GetEmbeddedTexture(path.C_Str());
    int w=0,h=0,channels=0;
    stbi_uc* decoded=nullptr;
    std::vector<unsigned char> raw;
    if(embedded && embedded->mHeight==0){
        decoded=stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(embedded->pcData),
                                      static_cast<int>(embedded->mWidth),&w,&h,&channels,4);
    }else if(embedded){
        w=static_cast<int>(embedded->mWidth); h=static_cast<int>(embedded->mHeight);
        raw.resize(static_cast<size_t>(w)*h*4);
        for(size_t i=0;i<static_cast<size_t>(w)*h;++i){
            raw[i*4+0]=embedded->pcData[i].r;
            raw[i*4+1]=embedded->pcData[i].g;
            raw[i*4+2]=embedded->pcData[i].b;
            raw[i*4+3]=embedded->pcData[i].a;
        }
    }else{
        decoded=stbi_load(path.C_Str(),&w,&h,&channels,4);
    }
    const unsigned char* pixels=decoded?decoded:(!raw.empty()?raw.data():nullptr);
    if(!pixels || w<=0 || h<=0){
        std::cerr<<"Could not decode material texture: "<<path.C_Str()<<"\n";
        if(decoded) stbi_image_free(decoded);
        return 0;
    }
    GLuint id=0; glGenTextures(1,&id); glBindTexture(GL_TEXTURE_2D,id);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,srgb?GL_SRGB8_ALPHA8:GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
    if(gMaxAniso>1.0f) glTexParameterf(GL_TEXTURE_2D,0x84FE /*GL_TEXTURE_MAX_ANISOTROPY*/,std::min(8.0f,gMaxAniso));
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    if(decoded) stbi_image_free(decoded);
    textureCache[key]=id; ownedMaterialTextures.push_back(id);
    std::cout<<"Loaded "<<(srgb?"sRGB":"linear")<<" texture "<<path.C_Str()<<" ("<<w<<"x"<<h<<")\n";
    return id;
}
GLuint getMaterialTexture(const aiScene* scene, aiMaterial* mat, aiTextureType type, bool srgb){
    aiString path;
    if(mat->GetTexture(type,0,&path)!=AI_SUCCESS) return 0;
    return uploadEmbeddedTexture(scene,path,srgb);
}

bool loadLamp(){
    Assimp::Importer importer;
    const aiScene* scene=importer.ReadFile(LAMP_PATH,
        aiProcess_Triangulate|aiProcess_GenSmoothNormals|aiProcess_CalcTangentSpace|
        aiProcess_JoinIdenticalVertices|aiProcess_PreTransformVertices);
    if(!scene || !scene->mRootNode){
        std::cerr<<"Could not load "<<LAMP_PATH<<": "<<importer.GetErrorString()<<"\n";
        return false;
    }
    glm::vec3 lo(1e9f),hi(-1e9f);
    for(unsigned m=0;m<scene->mNumMeshes;++m){
        aiMesh* src=scene->mMeshes[m];
        std::vector<float> v; v.reserve(static_cast<size_t>(src->mNumFaces)*3*14);
        for(unsigned f=0;f<src->mNumFaces;++f){
            const aiFace& face=src->mFaces[f];
            for(unsigned k=0;k<face.mNumIndices;++k){
                const unsigned i=face.mIndices[k];
                const aiVector3D p=src->mVertices[i];
                const aiVector3D n=src->HasNormals()?src->mNormals[i]:aiVector3D(0,1,0);
                const aiVector3D uv=src->HasTextureCoords(0)?src->mTextureCoords[0][i]:aiVector3D(0,0,0);
                const aiVector3D t=src->HasTangentsAndBitangents()?src->mTangents[i]:aiVector3D(1,0,0);
                const aiVector3D b=src->HasTangentsAndBitangents()?src->mBitangents[i]:aiVector3D(0,0,1);
                lo=glm::min(lo,glm::vec3(p.x,p.y,p.z)); hi=glm::max(hi,glm::vec3(p.x,p.y,p.z));
                v.insert(v.end(),{p.x,p.y,p.z,n.x,n.y,n.z,uv.x,uv.y,t.x,t.y,t.z,b.x,b.y,b.z});
            }
        }
        Mesh mesh;
        if(src->mMaterialIndex<scene->mNumMaterials){
            aiMaterial* mat=scene->mMaterials[src->mMaterialIndex];
            aiColor4D base(1,1,1,1);
            if(mat->Get(AI_MATKEY_BASE_COLOR,base)!=AI_SUCCESS)
                mat->Get(AI_MATKEY_COLOR_DIFFUSE,base);
            mesh.baseColorFactor=glm::vec4(base.r,base.g,base.b,base.a);
            mat->Get(AI_MATKEY_METALLIC_FACTOR,mesh.metallicFactor);
            mat->Get(AI_MATKEY_ROUGHNESS_FACTOR,mesh.roughnessFactor);

            mesh.baseColorTexture=getMaterialTexture(scene,mat,aiTextureType_BASE_COLOR,true);
            if(!mesh.baseColorTexture) mesh.baseColorTexture=getMaterialTexture(scene,mat,aiTextureType_DIFFUSE,true);
            mesh.metallicRoughnessTexture=getMaterialTexture(scene,mat,aiTextureType_UNKNOWN,false);
            if(!mesh.metallicRoughnessTexture) mesh.metallicRoughnessTexture=getMaterialTexture(scene,mat,aiTextureType_METALNESS,false);
            mesh.normalTexture=getMaterialTexture(scene,mat,aiTextureType_NORMALS,false);
            if(!mesh.normalTexture) mesh.normalTexture=getMaterialTexture(scene,mat,aiTextureType_NORMAL_CAMERA,false);
            // glTF occlusion arrives as LIGHTMAP in Assimp (AMBIENT_OCCLUSION in newer builds).
            mesh.occlusionTexture=getMaterialTexture(scene,mat,aiTextureType_LIGHTMAP,false);
            if(!mesh.occlusionTexture) mesh.occlusionTexture=getMaterialTexture(scene,mat,aiTextureType_AMBIENT_OCCLUSION,false);
            mesh.emissiveTexture=getMaterialTexture(scene,mat,aiTextureType_EMISSIVE,true);

            mesh.hasBaseColor=mesh.baseColorTexture!=0;
            mesh.hasMetallicRoughness=mesh.metallicRoughnessTexture!=0;
            mesh.hasNormal=mesh.normalTexture!=0;
            mesh.hasOcclusion=mesh.occlusionTexture!=0;
            mesh.hasEmissive=mesh.emissiveTexture!=0;
            // ORM packing: occlusion shares the metallic-roughness image (R channel).
            mesh.occlusionInMR=mesh.hasOcclusion && mesh.occlusionTexture==mesh.metallicRoughnessTexture;

            aiColor3D em(0,0,0);
            if(mat->Get(AI_MATKEY_COLOR_EMISSIVE,em)==AI_SUCCESS)
                mesh.emissiveFactor=glm::vec3(em.r,em.g,em.b);
#ifdef AI_MATKEY_EMISSIVE_INTENSITY
            { float ei=1.0f; if(mat->Get(AI_MATKEY_EMISSIVE_INTENSITY,ei)==AI_SUCCESS) mesh.emissiveFactor*=ei; }
#endif
#ifdef AI_MATKEY_GLTF_TEXTURE_SCALE
            if(mesh.hasNormal){ float s=1.0f; if(mat->Get(AI_MATKEY_GLTF_TEXTURE_SCALE(aiTextureType_NORMALS,0),s)==AI_SUCCESS) mesh.normalScale=s; }
#endif
#ifdef AI_MATKEY_GLTF_TEXTURE_STRENGTH
            if(mesh.hasOcclusion && !mesh.occlusionInMR){ float s=1.0f; if(mat->Get(AI_MATKEY_GLTF_TEXTURE_STRENGTH(aiTextureType_LIGHTMAP,0),s)==AI_SUCCESS) mesh.occlusionStrength=s; }
#endif
#ifdef AI_MATKEY_GLTF_ALPHAMODE
            {
                aiString am;
                if(mat->Get(AI_MATKEY_GLTF_ALPHAMODE,am)==AI_SUCCESS){
                    if(std::string(am.C_Str())=="MASK") mesh.alphaMode=1;
                    else if(std::string(am.C_Str())=="BLEND") mesh.alphaMode=2;
                }
                float cut=0.5f;
                if(mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF,cut)==AI_SUCCESS) mesh.alphaCutoff=cut;
            }
#endif
        }
        glGenVertexArrays(1,&mesh.vao); glGenBuffers(1,&mesh.vbo);
        glBindVertexArray(mesh.vao); glBindBuffer(GL_ARRAY_BUFFER,mesh.vbo);
        constexpr GLsizei stride=14*static_cast<GLsizei>(sizeof(float));
        glBufferData(GL_ARRAY_BUFFER,static_cast<GLsizeiptr>(v.size()*sizeof(float)),v.data(),GL_STATIC_DRAW);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,stride,(void*)(0));
        glEnableVertexAttribArray(1); glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,stride,(void*)(3*sizeof(float)));
        glEnableVertexAttribArray(2); glVertexAttribPointer(2,2,GL_FLOAT,GL_FALSE,stride,(void*)(6*sizeof(float)));
        glEnableVertexAttribArray(3); glVertexAttribPointer(3,3,GL_FLOAT,GL_FALSE,stride,(void*)(8*sizeof(float)));
        glEnableVertexAttribArray(4); glVertexAttribPointer(4,3,GL_FLOAT,GL_FALSE,stride,(void*)(11*sizeof(float)));
        mesh.count=static_cast<GLsizei>(v.size()/14); meshes.push_back(mesh);
        std::cout<<"Mesh material: base="<<(mesh.hasBaseColor?"YES":"NO")
                 <<" MR="<<(mesh.hasMetallicRoughness?"YES":"NO")
                 <<" normal="<<(mesh.hasNormal?"YES":"NO")
                 <<" occlusion="<<(mesh.hasOcclusion?(mesh.occlusionInMR?"YES(in MR)":"YES"):"NO")
                 <<" emissive="<<(mesh.hasEmissive?"YES":"NO")
                 <<" alphaMode="<<mesh.alphaMode
                 <<" metallic="<<mesh.metallicFactor<<" roughness="<<mesh.roughnessFactor<<"\n";
    }
    modelLo=lo; modelHi=hi;
    modelCenter=(lo+hi)*0.5f;
    const float extent=std::max({hi.x-lo.x,hi.y-lo.y,hi.z-lo.z});
    modelScale=extent>0.0001f?1.15f/extent:1.0f;
    std::cout<<"Loaded original textured lamp: "<<meshes.size()<<" mesh(es), normalized scale "<<modelScale<<"\n";
    return !meshes.empty();
}

// ------------------------------------------------------------- IBL / shadow ---
struct IBL { GLuint env=0, irradiance=0, prefilter=0, brdf=0; } ibl;
GLuint shadowFbo=0, shadowTex=0;
GLuint emptyVao=0;

GLuint makeCube(int size, bool mips){
    GLuint t=0; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_CUBE_MAP,t);
    for(int f=0;f<6;++f)
        glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+f,0,GL_RGB16F,size,size,0,GL_RGB,GL_FLOAT,nullptr);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MIN_FILTER,mips?GL_LINEAR_MIPMAP_LINEAR:GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_WRAP_R,GL_CLAMP_TO_EDGE);
    if(mips) glGenerateMipmap(GL_TEXTURE_CUBE_MAP);
    return t;
}

void bakeEnvironment(){
    GLuint fbo=0; glGenFramebuffers(1,&fbo); glBindFramebuffer(GL_FRAMEBUFFER,fbo);
    glBindVertexArray(emptyVao);
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
    const std::string cubeHead=std::string(kVer)+iblMath+cubeCommon;

    // 1) Procedural HDR studio.
    GLuint pEnv=makeProgram(std::string(kVer)+fullscreenVS, cubeHead+envFS);
    ibl.env=makeCube(ENV_SIZE,true);
    glUseProgram(pEnv);
    glUniform3fv(glGetUniformLocation(pEnv,"keyDir"),1,glm::value_ptr(KEY_DIR));
    glUniform3fv(glGetUniformLocation(pEnv,"fillDir"),1,glm::value_ptr(FILL_DIR));
    glUniform3fv(glGetUniformLocation(pEnv,"rimDir"),1,glm::value_ptr(RIM_DIR));
    glUniform1f(glGetUniformLocation(pEnv,"targetSize"),float(ENV_SIZE));
    glViewport(0,0,ENV_SIZE,ENV_SIZE);
    for(int f=0;f<6;++f){
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_CUBE_MAP_POSITIVE_X+f,ibl.env,0);
        glUniform1i(glGetUniformLocation(pEnv,"face"),f);
        glDrawArrays(GL_TRIANGLES,0,3);
    }
    glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.env); glGenerateMipmap(GL_TEXTURE_CUBE_MAP);

    // 2) Diffuse irradiance.
    GLuint pIrr=makeProgram(std::string(kVer)+fullscreenVS, cubeHead+irradianceFS);
    ibl.irradiance=makeCube(IRR_SIZE,false);
    glUseProgram(pIrr);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.env);
    glUniform1i(glGetUniformLocation(pIrr,"envMap"),0);
    glUniform1f(glGetUniformLocation(pIrr,"targetSize"),float(IRR_SIZE));
    glViewport(0,0,IRR_SIZE,IRR_SIZE);
    for(int f=0;f<6;++f){
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_CUBE_MAP_POSITIVE_X+f,ibl.irradiance,0);
        glUniform1i(glGetUniformLocation(pIrr,"face"),f);
        glDrawArrays(GL_TRIANGLES,0,3);
    }

    // 3) Roughness-prefiltered specular, one roughness per mip.
    GLuint pPre=makeProgram(std::string(kVer)+fullscreenVS, cubeHead+prefilterFS);
    ibl.prefilter=makeCube(PREF_SIZE,true);
    glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.prefilter);
    glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MAX_LEVEL,PREF_LEVELS-1);
    glUseProgram(pPre);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.env);
    glUniform1i(glGetUniformLocation(pPre,"envMap"),0);
    glUniform1f(glGetUniformLocation(pPre,"envRes"),float(ENV_SIZE));
    for(int mip=0;mip<PREF_LEVELS;++mip){
        const int size=PREF_SIZE>>mip;
        glViewport(0,0,size,size);
        glUniform1f(glGetUniformLocation(pPre,"targetSize"),float(size));
        glUniform1f(glGetUniformLocation(pPre,"roughness"),float(mip)/float(PREF_LEVELS-1));
        for(int f=0;f<6;++f){
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_CUBE_MAP_POSITIVE_X+f,ibl.prefilter,mip);
            glUniform1i(glGetUniformLocation(pPre,"face"),f);
            glDrawArrays(GL_TRIANGLES,0,3);
        }
    }

    // 4) Split-sum BRDF lookup table.
    GLuint pBrdf=makeProgram(std::string(kVer)+fullscreenVS, std::string(kVer)+iblMath+brdfFS);
    glGenTextures(1,&ibl.brdf); glBindTexture(GL_TEXTURE_2D,ibl.brdf);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RG16F,BRDF_SIZE,BRDF_SIZE,0,GL_RG,GL_FLOAT,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,ibl.brdf,0);
    glViewport(0,0,BRDF_SIZE,BRDF_SIZE);
    glUseProgram(pBrdf);
    glUniform1f(glGetUniformLocation(pBrdf,"targetSize"),float(BRDF_SIZE));
    glDrawArrays(GL_TRIANGLES,0,3);

    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
        std::cerr<<"IBL framebuffer incomplete\n";

    glBindFramebuffer(GL_FRAMEBUFFER,0);
    glDeleteFramebuffers(1,&fbo);
    glDeleteProgram(pEnv); glDeleteProgram(pIrr); glDeleteProgram(pPre); glDeleteProgram(pBrdf);
    glEnable(GL_DEPTH_TEST);
    std::cout<<"Baked procedural studio IBL (env "<<ENV_SIZE<<", irradiance "<<IRR_SIZE
             <<", prefilter "<<PREF_SIZE<<"x"<<PREF_LEVELS<<" levels, BRDF LUT "<<BRDF_SIZE<<")\n";
}

void initShadowMap(){
    glGenTextures(1,&shadowTex); glBindTexture(GL_TEXTURE_2D,shadowTex);
    glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT24,SHADOW_SIZE,SHADOW_SIZE,0,GL_DEPTH_COMPONENT,GL_FLOAT,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_BORDER);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_BORDER);
    const float border[4]={1,1,1,1};
    glTexParameterfv(GL_TEXTURE_2D,GL_TEXTURE_BORDER_COLOR,border);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
    glGenFramebuffers(1,&shadowFbo); glBindFramebuffer(GL_FRAMEBUFFER,shadowFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,shadowTex,0);
    glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
        std::cerr<<"Shadow framebuffer incomplete\n";
    glBindFramebuffer(GL_FRAMEBUFFER,0);
}

// ------------------------------------------------------------ 2D overlay ---
Prog modelProgram, depthProgram, floorProgram;
GLuint bgProgram=0,flatProgram=0,bgTexture=0,bgVao=0,bgVbo=0,flatVao=0,flatVbo=0;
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
    glGenVertexArrays(1,&emptyVao);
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

// ------------------------------------------------------------ game state ---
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
    glfwWindowHint(GLFW_SAMPLES,4);   // MSAA: smooth lamp edges over the camera feed
    GLFWwindow* window=glfwCreateWindow(WINDOW_W,WINDOW_H,"The Wish Gone Wrong — AR Lamp",nullptr,nullptr);
    if(!window){ glfwTerminate(); return 1; }
    glfwMakeContextCurrent(window); glfwSwapInterval(1);
    if(!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)){ std::cerr<<"GLAD init failed\n"; return 1; }
    glEnable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glEnable(GL_MULTISAMPLE);
    glEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
    glGetFloatv(0x84FF /*GL_MAX_TEXTURE_MAX_ANISOTROPY*/,&gMaxAniso);
    while(glGetError()!=GL_NO_ERROR) {}

    bgProgram=makeProgram(backgroundVS,backgroundFS);
    flatProgram=makeProgram(flatVS,flatFS);
    modelProgram.id=makeProgram(modelVS,std::string(kVer)+shadowGLSL+modelFSBody);
    depthProgram.id=makeProgram(depthVS,depthFS);
    floorProgram.id=makeProgram(floorVS,std::string(kVer)+shadowGLSL+floorFSBody);
    initQuad();
    bakeEnvironment();
    initShadowMap();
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

    // Look-dev state.
    bool lightEstimation=true, shadowsEnabled=true, groundShadow=true, turntableOn=false;
    float exposure=1.0f, turntableAngle=0.0f;
    glm::vec3 camTint(1.0f); float camGain=1.0f;
    float floorY=0.0f; bool floorInit=false;
    std::array<bool,GLFW_KEY_LAST+1> keyPrev{};
    auto keyEdge=[&](int key){
        const bool d=glfwGetKey(window,key)==GLFW_PRESS;
        const bool e=d&&!keyPrev[key]; keyPrev[key]=d; return e;
    };

    while(!glfwWindowShouldClose(window)){
        glfwPollEvents();
        auto now=std::chrono::steady_clock::now();
        float dt=std::chrono::duration<float>(now-lastTime).count(); lastTime=now;
        int fbW=WINDOW_W,fbH=WINDOW_H; glfwGetFramebufferSize(window,&fbW,&fbH);
        Hand h[2]; { std::lock_guard<std::mutex> lock(handMutex); h[0]=hands[0]; h[1]=hands[1]; }

        // Debug keys (no hands needed to evaluate the look).
        if(keyEdge(GLFW_KEY_SPACE) && stage==Stage::WaitingForSnap){
            stage=Stage::Smoke; stageStart=now; lampScreen={.5f,.56f};
        }
        if(keyEdge(GLFW_KEY_T)){ turntableOn=!turntableOn; std::cout<<"Turntable "<<(turntableOn?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_L)){ lightEstimation=!lightEstimation; std::cout<<"Light estimation "<<(lightEstimation?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_S)){ shadowsEnabled=!shadowsEnabled; std::cout<<"Shadows "<<(shadowsEnabled?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_G)){ groundShadow=!groundShadow; std::cout<<"Ground shadow "<<(groundShadow?"ON":"OFF")<<"\n"; }
        if(glfwGetKey(window,GLFW_KEY_UP)==GLFW_PRESS)   exposure*=std::exp(dt*0.8f);
        if(glfwGetKey(window,GLFW_KEY_DOWN)==GLFW_PRESS) exposure*=std::exp(-dt*0.8f);
        exposure=std::clamp(exposure,0.2f,4.0f);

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

                // Cheap light estimation: average the feed, tint/scale the lamp's ambient.
                if(lightEstimation){
                    double sr=0,sg=0,sb=0; size_t cnt=0;
                    const size_t total=static_cast<size_t>(w)*hh;
                    for(size_t i=0;i<total;i+=37){ sr+=pixels[i*3]; sg+=pixels[i*3+1]; sb+=pixels[i*3+2]; ++cnt; }
                    if(cnt){
                        glm::vec3 m(float(sr/cnt)/255.0f,float(sg/cnt)/255.0f,float(sb/cnt)/255.0f);
                        m=glm::pow(glm::max(m,glm::vec3(0.001f)),glm::vec3(2.2f));
                        const float lum=glm::dot(m,glm::vec3(0.2126f,0.7152f,0.0722f));
                        const glm::vec3 tint=glm::clamp(glm::mix(glm::vec3(1.0f),m/lum,0.5f),glm::vec3(0.8f),glm::vec3(1.25f));
                        const float gain=std::clamp(std::sqrt(lum/0.15f),0.6f,1.4f);
                        const float k=std::min(1.0f,dt*2.0f);
                        camTint+=(tint-camTint)*k; camGain+=(gain-camGain)*k;
                    }
                }
                stbi_image_free(pixels); cameraReady=true;
            }
        }
        if(!lightEstimation){ camTint=glm::vec3(1.0f); camGain=1.0f; }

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

        // ---- Lamp transform, bounds and shadow pass -------------------------
        const bool lampVisible=(stage==Stage::Lamp||stage==Stage::Choices||stage==Stage::Chosen);
        glm::mat4 model(1.0f), lightVP(1.0f);
        glm::vec3 lampCenter(0.0f); float lampRadius=0.5f, shadowWorldTexel=0.002f;
        if(lampVisible){
            if(turntableOn) turntableAngle+=dt*0.6f;
            const float s=modelScale*.80f*lampScale;
            model=glm::translate(model,glm::vec3(lampPos.x,lampPos.y,0.0f));
            model=glm::rotate(model,lampAngle,glm::vec3(0,0,1));
            model=glm::rotate(model,lampYaw*0.65f,glm::vec3(0,1,0));
            model=glm::rotate(model,lampPitch*0.65f,glm::vec3(1,0,0));
            model=glm::rotate(model,glm::radians(-12.0f)+turntableAngle,glm::vec3(0,1,0));
            model=glm::scale(model,glm::vec3(s));
            model=glm::translate(model,-modelCenter);

            lampCenter=glm::vec3(model*glm::vec4(modelCenter,1.0f));
            lampRadius=0.5f*glm::length(modelHi-modelLo)*s;
            // Lowest point of the oriented bounding box = where the ground plane sits.
            float minY=1e9f;
            for(int c=0;c<8;++c){
                const glm::vec3 corner((c&1)?modelHi.x:modelLo.x,(c&2)?modelHi.y:modelLo.y,(c&4)?modelHi.z:modelLo.z);
                minY=std::min(minY,(model*glm::vec4(corner,1.0f)).y);
            }
            if(!floorInit){ floorY=minY; floorInit=true; }
            floorY+=((minY-0.004f)-floorY)*std::min(1.0f,dt*10.0f);

            const float ext=lampRadius*2.4f;
            const glm::mat4 lightView=glm::lookAt(lampCenter+KEY_DIR*8.0f,lampCenter,glm::vec3(0,1,0));
            lightVP=glm::ortho(-ext,ext,-ext,ext,2.0f,16.0f)*lightView;
            shadowWorldTexel=2.0f*ext/float(SHADOW_SIZE);

            if(shadowsEnabled){
                glBindFramebuffer(GL_FRAMEBUFFER,shadowFbo);
                glViewport(0,0,SHADOW_SIZE,SHADOW_SIZE);
                glDepthMask(GL_TRUE); glClear(GL_DEPTH_BUFFER_BIT);
                glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1.5f,2.0f);
                glUseProgram(depthProgram.id);
                glUniformMatrix4fv(depthProgram("lightVP"),1,GL_FALSE,glm::value_ptr(lightVP));
                glUniformMatrix4fv(depthProgram("model"),1,GL_FALSE,glm::value_ptr(model));
                for(const Mesh& mesh:meshes){
                    if(mesh.alphaMode==2) continue;
                    glBindVertexArray(mesh.vao); glDrawArrays(GL_TRIANGLES,0,mesh.count);
                }
                glDisable(GL_POLYGON_OFFSET_FILL);
                glBindFramebuffer(GL_FRAMEBUFFER,0);
            }
        }
        glViewport(0,0,fbW,fbH);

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

        if(lampVisible){
            // Shadow map on unit 8 (shared by the lamp and the ground catcher).
            glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D,shadowTex);

            // Ground shadow catcher: darkens only the camera feed beneath the lamp.
            if(shadowsEnabled && groundShadow){
                glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
                glUseProgram(floorProgram.id);
                const glm::mat4 viewProj=projection*view;
                glUniformMatrix4fv(floorProgram("viewProj"),1,GL_FALSE,glm::value_ptr(viewProj));
                glUniformMatrix4fv(floorProgram("lightVP"),1,GL_FALSE,glm::value_ptr(lightVP));
                glUniform3f(floorProgram("center"),lampCenter.x,floorY,lampCenter.z);
                glUniform1f(floorProgram("halfSize"),lampRadius*4.0f);
                glUniform1f(floorProgram("radius"),lampRadius);
                glUniform1f(floorProgram("strength"),0.55f);
                glUniform3fv(floorProgram("keyDir"),1,glm::value_ptr(KEY_DIR));
                glUniform1i(floorProgram("shadowMap"),8);
                glUniform1f(floorProgram("shadowTexel"),1.0f/float(SHADOW_SIZE));
                glUniform1f(floorProgram("shadowWorldTexel"),shadowWorldTexel);
                glBindVertexArray(emptyVao); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
                glDepthMask(GL_TRUE); glDisable(GL_BLEND);
            }

            glUseProgram(modelProgram.id);
            glUniformMatrix4fv(modelProgram("model"),1,GL_FALSE,glm::value_ptr(model));
            glUniformMatrix4fv(modelProgram("view"),1,GL_FALSE,glm::value_ptr(view));
            glUniformMatrix4fv(modelProgram("projection"),1,GL_FALSE,glm::value_ptr(projection));
            glUniformMatrix4fv(modelProgram("lightVP"),1,GL_FALSE,glm::value_ptr(lightVP));
            glUniform3f(modelProgram("cameraPos"),0,0,3.2f);
            glUniform3fv(modelProgram("keyDir"),1,glm::value_ptr(KEY_DIR));
            glUniform3fv(modelProgram("fillDir"),1,glm::value_ptr(FILL_DIR));
            glUniform3fv(modelProgram("rimDir"),1,glm::value_ptr(RIM_DIR));
            glUniform3f(modelProgram("keyColor"),3.4f,3.0f,2.5f);
            glUniform3f(modelProgram("fillColor"),0.8f,1.0f,1.4f);
            glUniform3f(modelProgram("rimColor"),1.8f,1.6f,1.4f);
            glUniform1i(modelProgram("shadowsOn"),shadowsEnabled?1:0);
            glUniform3fv(modelProgram("envTint"),1,glm::value_ptr(camTint));
            glUniform1f(modelProgram("envIntensity"),camGain);
            glUniform1f(modelProgram("exposure"),exposure);
            glUniform1f(modelProgram("prefilterMaxLod"),float(PREF_LEVELS-1));
            glUniform1f(modelProgram("shadowTexel"),1.0f/float(SHADOW_SIZE));
            glUniform1f(modelProgram("shadowWorldTexel"),shadowWorldTexel);
            glUniform1i(modelProgram("baseColorMap"),0);
            glUniform1i(modelProgram("metallicRoughnessMap"),1);
            glUniform1i(modelProgram("normalMap"),2);
            glUniform1i(modelProgram("occlusionMap"),3);
            glUniform1i(modelProgram("emissiveMap"),4);
            glUniform1i(modelProgram("irradianceMap"),5);
            glUniform1i(modelProgram("prefilterMap"),6);
            glUniform1i(modelProgram("brdfLUT"),7);
            glUniform1i(modelProgram("shadowMap"),8);
            glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.irradiance);
            glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.prefilter);
            glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,ibl.brdf);

            auto bindTex=[](int unit,GLuint tex){ glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,tex); };
            auto drawMeshes=[&](bool blendPass){
                for(const Mesh& mesh:meshes){
                    if((mesh.alphaMode==2)!=blendPass) continue;
                    glBindVertexArray(mesh.vao);
                    bindTex(0,mesh.baseColorTexture);
                    bindTex(1,mesh.metallicRoughnessTexture);
                    bindTex(2,mesh.normalTexture);
                    bindTex(3,mesh.occlusionTexture);
                    bindTex(4,mesh.emissiveTexture);
                    glUniform1i(modelProgram("hasBaseColor"),mesh.hasBaseColor?1:0);
                    glUniform1i(modelProgram("hasMetallicRoughness"),mesh.hasMetallicRoughness?1:0);
                    glUniform1i(modelProgram("hasNormal"),mesh.hasNormal?1:0);
                    glUniform1i(modelProgram("hasOcclusion"),mesh.hasOcclusion?1:0);
                    glUniform1i(modelProgram("hasEmissive"),mesh.hasEmissive?1:0);
                    glUniform1i(modelProgram("occlusionInMR"),mesh.occlusionInMR?1:0);
                    glUniform4fv(modelProgram("baseColorFactor"),1,glm::value_ptr(mesh.baseColorFactor));
                    glUniform3fv(modelProgram("emissiveFactor"),1,glm::value_ptr(mesh.emissiveFactor));
                    glUniform1f(modelProgram("metallicFactor"),mesh.metallicFactor);
                    glUniform1f(modelProgram("roughnessFactor"),mesh.roughnessFactor);
                    glUniform1f(modelProgram("normalScale"),mesh.normalScale);
                    glUniform1f(modelProgram("occlusionStrength"),mesh.occlusionStrength);
                    glUniform1i(modelProgram("alphaMode"),mesh.alphaMode);
                    glUniform1f(modelProgram("alphaCutoff"),mesh.alphaCutoff);
                    glDrawArrays(GL_TRIANGLES,0,mesh.count);
                }
            };
            drawMeshes(false);
            glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA); glDepthMask(GL_FALSE);
            drawMeshes(true);
            glDepthMask(GL_TRUE); glDisable(GL_BLEND);
            glActiveTexture(GL_TEXTURE0);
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
            glfwSetWindowTitle(window,"The Wish Gone Wrong | Show both hands and SNAP (or press SPACE)");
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
    for(GLuint texture:ownedMaterialTextures) glDeleteTextures(1,&texture);
    glDeleteTextures(1,&ibl.env); glDeleteTextures(1,&ibl.irradiance);
    glDeleteTextures(1,&ibl.prefilter); glDeleteTextures(1,&ibl.brdf);
    glDeleteTextures(1,&shadowTex); glDeleteFramebuffers(1,&shadowFbo);
    glDeleteTextures(1,&bgTexture);
    glDeleteVertexArrays(1,&bgVao); glDeleteBuffers(1,&bgVbo);
    glDeleteVertexArrays(1,&flatVao); glDeleteBuffers(1,&flatVbo);
    glDeleteVertexArrays(1,&emptyVao);
    glDeleteProgram(bgProgram); glDeleteProgram(flatProgram);
    glDeleteProgram(modelProgram.id); glDeleteProgram(depthProgram.id); glDeleteProgram(floorProgram.id);
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
