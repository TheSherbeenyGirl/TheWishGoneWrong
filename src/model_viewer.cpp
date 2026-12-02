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
#include <network_config.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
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
#include <alsa/asoundlib.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstddef>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unordered_map>
#include <filesystem>
#include <random>

#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>

namespace {
constexpr int WINDOW_W = 1280;
constexpr int WINDOW_H = 720;
const int HAND_PORT = network_config::handsPort;
const int CAMERA_PORT = network_config::cameraPort;
const int MARKER_PORT = network_config::markerPort;
const int OCCLUSION_PORT = network_config::occlusionPort;
constexpr const char* LAMP_PATH = "assets/models/lamp.glb";

// Rendering quality knobs.
constexpr int SHADOW_SIZE = 2048;
constexpr int ENV_SIZE = 256;
constexpr int IRR_SIZE = 32;
constexpr int PREF_SIZE = 128;
constexpr int PREF_LEVELS = 6;
constexpr int BRDF_SIZE = 256;
constexpr float MARKER_RUB_GRACE_SECONDS = 0.45f;
// Story flow timing (seconds) and thresholds.
constexpr float LAMP_APPEAR_SECONDS = 0.7f;      // lamp grows in after the snap
constexpr float COVER_ARM_SECONDS = 1.0f;        // lamp must be on screen this long first
constexpr float COVER_HOLD_SECONDS = 0.5f;       // hand must stay over the marker this long
constexpr float COVER_MIN_FRACTION = 0.55f;      // share of the marker the hand must hide
constexpr float SMOKE_COVER_SECONDS = 1.8f;      // smoke grows from the spout to full screen
constexpr float SMOKE_LAMP_HIDE_SECONDS = 1.4f;  // lamp is hidden once the smoke is this thick
constexpr float SMOKE_MIN_HOLD_SECONDS = 3.0f;   // full-screen pause when audio 1 is missing
constexpr float SMOKE_AFTER_AUDIO_SECONDS = 0.4f;
constexpr float SMOKE_FADE_SECONDS = 1.2f;
constexpr float WISH_DWELL_SECONDS = 1.2f;       // hand must rest on a wish box this long
constexpr float GESTURE_SNAP_WINDOW_SECONDS = 0.35f;
// This point was measured in the transformed mesh coordinates of the current
// assets/models/lamp.glb, at the open end of its spout.
const glm::vec3 LAMP_SPOUT_MODEL(0.0f, 7.9f, -5.4f);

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
const char* handOcclusionFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform sampler2D cameraTex, handMaskTex, virtualDepthTex;
uniform float handDepth0, handDepth1, nearPlane, farPlane;
uniform bool debugMask;
void main(){
    float label=texture(handMaskTex,Tex).r*255.0;
    if(label<64.0) discard;
    if(debugMask){
        Frag=(label>190.0)?vec4(0.05,0.85,1.0,1.0):vec4(1.0,0.32,0.08,1.0);
        return;
    }
    float handDepth=(label>190.0)?handDepth1:handDepth0;
    float z=texture(virtualDepthTex,vec2(Tex.x,1.0-Tex.y)).r;
    float virtualDepth=(2.0*nearPlane*farPlane)/
        (farPlane+nearPlane-(2.0*z-1.0)*(farPlane-nearPlane));
    // Monocular hand depth is approximate; tolerate small depth-estimation
    // errors so a hand actually touching the lamp wins the comparison.
    if(handDepth+0.12<virtualDepth) Frag=texture(cameraTex,Tex);
    else discard;
}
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
const char* occlusionDepthVS = R"(
#version 460 core
layout(location=0) in vec3 aPos;
uniform mat4 model, view, projection;
void main(){ gl_Position=projection*view*model*vec4(aPos,1.0); }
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
const char* smokeVS = R"(
#version 460 core
layout(location=0) in vec2 p;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 center;
layout(location=3) in vec2 halfSize;
layout(location=4) in vec4 tint;
layout(location=5) in float seed;
out vec2 Tex;
out vec4 Tint;
flat out float Seed;
void main(){
    Tex=uv; Tint=tint; Seed=seed;
    gl_Position=vec4(center+p*halfSize,0.0,1.0);
}
)";
const char* smokeFS = R"(
#version 460 core
in vec2 Tex; in vec4 Tint; flat in float Seed; out vec4 Frag;
uniform float elapsed;
float hash21(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7))+Seed*19.7)*43758.5453); }
float noise2(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash21(i),hash21(i+vec2(1,0)),f.x),
               mix(hash21(i+vec2(0,1)),hash21(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){
    float v=0.0,a=0.55;
    for(int i=0;i<4;++i){ v+=noise2(p)*a; p=p*2.03+vec2(7.1,3.7); a*=0.5; }
    return v/1.03125;
}
void main(){
    vec2 q=Tex*2.0-1.0;
    float n=fbm(Tex*4.5+vec2(elapsed*0.11,-elapsed*0.08));
    float edge=0.88+(n-0.5)*0.52;
    float cloud=1.0-smoothstep(edge-0.15,edge+0.12,length(q));
    float folds=0.72+0.28*fbm(Tex*8.0+Seed*13.0+elapsed*0.04);
    float alpha=cloud*folds*Tint.a;
    if(alpha<0.008) discard;
    vec3 smoke=mix(Tint.rgb,vec3(0.50,0.48,0.49),clamp(n*0.8,0.0,0.7));
    Frag=vec4(smoke,alpha);
}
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
// Camera frames are decoded on the receiver thread, so the render loop only
// uploads ready RGB pixels and never waits on JPEG decoding.
struct CameraFrame {
    std::vector<unsigned char> rgb;
    int width=0, height=0;
    uint64_t sequence = 0;
};
std::mutex frameMutex;
CameraFrame latestFrame;
std::atomic<bool> running{true};
std::atomic<int> cameraListenFd{-1};
std::atomic<int> cameraClientFd{-1};
std::atomic<int64_t> lastCameraDataMs{0};
std::atomic<int64_t> lastHandDataMs{0};
std::atomic<int64_t> lastMarkerDataMs{0};
std::atomic<int64_t> lastOcclusionDataMs{0};
std::atomic<int> discoverySocketFd{-1};
struct OcclusionFrame {
    std::vector<unsigned char> mask;   // decoded 8-bit hand mask, width*height
    size_t maskPixels=0;
    uint32_t sequence=0;
    uint16_t width=0,height=0;
    float depth0=10.0f,depth1=10.0f;
    std::chrono::steady_clock::time_point received{};
};
std::mutex occlusionMutex;
OcclusionFrame latestOcclusionFrame;
std::atomic<int> occlusionListenFd{-1};
std::atomic<int> occlusionClientFd{-1};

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
int64_t networkNowMs(){
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
void discoveryServer(){
    const int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0){ std::cerr<<"Network discovery socket creation failed\n"; return; }
    discoverySocketFd.store(fd);
    int yes=1; setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    timeval timeout{}; timeout.tv_usec=250000;
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    sockaddr_in addr{}; addr.sin_family=AF_INET;
    addr.sin_port=htons(network_config::discoveryPort); addr.sin_addr.s_addr=INADDR_ANY;
    if(bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0){
        std::cerr<<"Network discovery bind failed on UDP "<<network_config::discoveryPort<<"\n";
        close(fd); discoverySocketFd.store(-1); return;
    }
    std::cout<<"Network discovery listening on UDP "<<network_config::discoveryPort<<"\n";
    char packet[128];
    while(running){
        sockaddr_in peer{}; socklen_t peerSize=sizeof(peer);
        const ssize_t n=recvfrom(fd,packet,sizeof(packet),0,
            reinterpret_cast<sockaddr*>(&peer),&peerSize);
        if(n<0){ if(!running) break; continue; }
        static constexpr char request[]="TWGW_DISCOVER_V1";
        if(n!=static_cast<ssize_t>(sizeof(request)-1) ||
           std::memcmp(packet,request,sizeof(request)-1)!=0) continue;
        const std::string response="TWGW_SERVER_V1 "+std::to_string(CAMERA_PORT)+" "+
            std::to_string(HAND_PORT)+" "+std::to_string(MARKER_PORT)+" "+
            std::to_string(OCCLUSION_PORT);
        if(sendto(fd,response.data(),response.size(),0,
             reinterpret_cast<sockaddr*>(&peer),peerSize)<0)
            std::cerr<<"Could not reply to network discovery request\n";
    }
    close(fd); discoverySocketFd.store(-1);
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
            lastCameraDataMs.store(networkNowMs());
            cv::Mat bgr=cv::imdecode(cv::Mat(1,static_cast<int>(data.size()),CV_8UC1,data.data()),cv::IMREAD_COLOR);
            if(bgr.empty()) continue;
            CameraFrame decoded;
            decoded.width=bgr.cols; decoded.height=bgr.rows;
            decoded.rgb.resize(static_cast<size_t>(bgr.cols)*bgr.rows*3);
            cv::Mat rgb(bgr.rows,bgr.cols,CV_8UC3,decoded.rgb.data());
            cv::cvtColor(bgr,rgb,cv::COLOR_BGR2RGB);
            {
                std::lock_guard<std::mutex> lock(frameMutex);
                decoded.sequence=latestFrame.sequence+1;
                latestFrame=std::move(decoded);
            }
        }
        cameraClientFd.store(-1);
        close(client);
        if(running) std::cout<<"Phone video disconnected; waiting for reconnect.\n";
    }
    cameraListenFd.store(-1);
    close(server);
}

void occlusionServer(){
    int server=socket(AF_INET,SOCK_STREAM,0);
    if(server<0){ std::cerr<<"Hand occlusion TCP socket creation failed\n"; return; }
    occlusionListenFd.store(server);
    int yes=1; setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_port=htons(OCCLUSION_PORT);
    addr.sin_addr.s_addr=INADDR_ANY;
    if(bind(server,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0 ||
       listen(server,1)<0){
        std::cerr<<"Hand occlusion TCP server failed on "<<OCCLUSION_PORT<<"\n";
        close(server); occlusionListenFd.store(-1); return;
    }
    std::cout<<"Waiting for hand masks on TCP "<<OCCLUSION_PORT<<"...\n";
    while(running){
        int client=accept(server,nullptr,nullptr);
        if(client<0){ if(!running) break; continue; }
        occlusionClientFd.store(client);
        std::cout<<"Hand occlusion stream connected.\n";
        while(running){
            uint32_t netLen=0;
            if(!recvAll(client,&netLen,4)) break;
            const uint32_t len=ntohl(netLen);
            if(len<24 || len>8*1024*1024) break;
            std::vector<unsigned char> packet(len);
            if(!recvAll(client,packet.data(),packet.size())) break;
            if(std::memcmp(packet.data(),"HOCC",4)!=0) continue;
            uint32_t sequence=0,pngLen=0;
            uint16_t width=0,height=0;
            float depth0=0,depth1=0;
            std::memcpy(&sequence,packet.data()+4,4);
            std::memcpy(&width,packet.data()+8,2);
            std::memcpy(&height,packet.data()+10,2);
            std::memcpy(&depth0,packet.data()+12,4);
            std::memcpy(&depth1,packet.data()+16,4);
            std::memcpy(&pngLen,packet.data()+20,4);
            if(!width || !height || width>4096 || height>4096 ||
               pngLen!=len-24 || !std::isfinite(depth0) || !std::isfinite(depth1) ||
               depth0<=0 || depth1<=0) continue;
            OcclusionFrame frame;
            frame.sequence=sequence; frame.width=width; frame.height=height;
            frame.depth0=depth0; frame.depth1=depth1;
            cv::Mat png(1,static_cast<int>(pngLen),CV_8UC1,packet.data()+24);
            cv::Mat mask=cv::imdecode(png,cv::IMREAD_GRAYSCALE);
            if(mask.empty()||mask.cols!=width||mask.rows!=height||!mask.isContinuous()) continue;
            frame.mask.assign(mask.data,mask.data+mask.total());
            frame.maskPixels=static_cast<size_t>(cv::countNonZero(mask>32));
            frame.received=std::chrono::steady_clock::now();
            lastOcclusionDataMs.store(networkNowMs());
            std::lock_guard<std::mutex> lock(occlusionMutex);
            latestOcclusionFrame=std::move(frame);
        }
        occlusionClientFd.store(-1);
        close(client);
        if(running) std::cout<<"Hand occlusion stream disconnected; waiting for reconnect.\n";
    }
    occlusionListenFd.store(-1);
    close(server);
}

struct Hand {
    bool present=false;
    float confidence=0.0f;
    float x=0.5f, y=0.5f;
    float indexTipX=0.5f,indexTipY=0.5f;
    float roll=0.0f;
    float tiltX=0.0f, tiltY=0.0f;
    std::array<glm::vec3,21> landmarks{};
};
struct OneEuroFilter {
    bool initialized=false;
    float previousRaw=0.0f, filtered=0.0f, filteredDerivative=0.0f;
    static float alpha(float cutoff,float dt){
        const float tau=1.0f/(6.28318530718f*cutoff);
        return 1.0f/(1.0f+tau/dt);
    }
    float update(float value,float dt){
        if(!initialized){
            initialized=true; previousRaw=filtered=value; filteredDerivative=0.0f;
            return value;
        }
        dt=std::clamp(dt,0.001f,0.1f);
        const float derivative=(value-previousRaw)/dt;
        previousRaw=value;
        filteredDerivative+=alpha(1.0f,dt)*(derivative-filteredDerivative);
        const float cutoff=1.4f+0.08f*std::abs(filteredDerivative);
        filtered+=alpha(cutoff,dt)*(value-filtered);
        return filtered;
    }
};
struct HandCursorState {
    bool initialized=false;
    glm::vec2 position{0.5f,0.5f};
    std::chrono::steady_clock::time_point lastSeen{};
};
std::mutex handMutex;
Hand hands[2];
std::atomic<int> handSocketFd{-1};

// ARUC accepts the legacy 84/88-byte packets and the current 120-byte packet,
// which also carries the four normalized detector corners.
struct MarkerPose {
    bool valid=false, visible=false, hasSequence=false;
    uint32_t sequence=0, source=0;
    float width=0, height=0, fx=0, fy=0, cx=0, cy=0;
    bool hasCorners=false;
    std::array<glm::vec2,4> corners{};
    glm::mat3 rotation{1.0f};
    glm::vec3 translation{0.0f};
    std::chrono::steady_clock::time_point received{}, lastPacket{}, regionReceived{};
};
std::mutex markerMutex;
MarkerPose latestMarkerPose;
std::atomic<int> markerSocketFd{-1};

void markerServer() {
    const int fd=socket(AF_INET,SOCK_DGRAM,0);
    if(fd<0){ std::cerr<<"Could not create marker UDP socket\n"; return; }
    markerSocketFd.store(fd);
    int yes=1;
    setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    timeval timeout{}; timeout.tv_usec=150000;
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));

    sockaddr_in addr{};
    addr.sin_family=AF_INET; addr.sin_port=htons(MARKER_PORT); addr.sin_addr.s_addr=INADDR_ANY;
    if(bind(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))<0){
        std::cerr<<"Could not bind marker UDP "<<MARKER_PORT<<"\n";
        close(fd); markerSocketFd.store(-1); return;
    }
    std::cout<<"ArUco pose receiver listening on UDP "<<MARKER_PORT<<"\n";

    unsigned char packet[128];
    while(running){
        const ssize_t n=recvfrom(fd,packet,sizeof(packet),0,nullptr,nullptr);
        if(n<0){ if(!running) break; continue; }
        if((n!=84 && n!=88 && n!=120) || std::memcmp(packet,"ARUC",4)!=0) continue;
        lastMarkerDataMs.store(networkNowMs());
        uint32_t sequence=0;
        uint32_t valid=0;
        std::memcpy(&sequence,packet+4,sizeof(sequence));
        std::memcpy(&valid,packet+8,sizeof(valid));
        const size_t floatCount=(n==84)?18u:((n==88)?19u:27u);
        float values[27]{};
        std::memcpy(values,packet+12,floatCount*sizeof(float));
        const size_t rOffset=(n==84)?6u:7u;
        const size_t tOffset=rOffset+9u;
        bool finite=true;
        for(size_t i=0;i<floatCount;++i) finite=finite&&std::isfinite(values[i]);
        const auto now=std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(markerMutex);
        const bool senderRestarted=latestMarkerPose.hasSequence &&
            std::chrono::duration<float>(now-latestMarkerPose.lastPacket).count()>1.0f;
        if(latestMarkerPose.hasSequence && !senderRestarted &&
           static_cast<int32_t>(sequence-latestMarkerPose.sequence)<=0) continue;
        latestMarkerPose.hasSequence=true;
        latestMarkerPose.sequence=sequence;
        latestMarkerPose.source=valid;
        latestMarkerPose.lastPacket=now;
        latestMarkerPose.visible=((valid==1 || valid==2 || valid==3) && finite && values[0]>0 && values[1]>0 &&
            values[2]>0 && values[3]>0 && values[tOffset+2]>0);
        if(!latestMarkerPose.visible) continue; // HOLD the last valid pose.

        latestMarkerPose.valid=true;
        latestMarkerPose.width=values[0]; latestMarkerPose.height=values[1];
        latestMarkerPose.fx=values[2]; latestMarkerPose.fy=values[3];
        latestMarkerPose.cx=values[4]; latestMarkerPose.cy=values[5];
        for(int row=0;row<3;++row)
            for(int col=0;col<3;++col)
                latestMarkerPose.rotation[col][row]=values[rOffset+row*3+col];
        latestMarkerPose.translation=glm::vec3(
            values[tOffset],values[tOffset+1],values[tOffset+2]);
        latestMarkerPose.received=now;
        if(n==120){
            bool cornersOk=true;
            for(int i=0;i<4;++i){
                const float x=values[19+i*2],y=values[20+i*2];
                cornersOk=cornersOk&&x>=-0.05f&&x<=1.05f&&y>=-0.05f&&y<=1.05f;
                latestMarkerPose.corners[i]=glm::vec2(x,y);
            }
            if(cornersOk){
                latestMarkerPose.hasCorners=true;
                if(valid==1 || valid==2) latestMarkerPose.regionReceived=now;
            }
        }else{
            // Backward compatibility: project the configured-size marker plane
            // from the existing pose and intrinsics when no corners were sent.
            const float markerSize=(n==88&&values[6]>0.0f)?values[6]:0.06f;
            const float half=markerSize*0.5f;
            const glm::vec3 object[4]={{-half,half,0},{half,half,0},{half,-half,0},{-half,-half,0}};
            for(int i=0;i<4;++i){
                const glm::vec3 c=latestMarkerPose.rotation*object[i]+latestMarkerPose.translation;
                if(c.z<=0.0f){ latestMarkerPose.hasCorners=false; break; }
                latestMarkerPose.corners[i]=glm::vec2(
                    (latestMarkerPose.fx*c.x/c.z+latestMarkerPose.cx)/latestMarkerPose.width,
                    (latestMarkerPose.fy*c.y/c.z+latestMarkerPose.cy)/latestMarkerPose.height);
                latestMarkerPose.hasCorners=true;
            }
            if(latestMarkerPose.hasCorners&&(valid==1||valid==2)) latestMarkerPose.regionReceived=now;
        }
    }
    close(fd); markerSocketFd.store(-1);
}

// H2PK packet: 4-byte magic, 4-byte sequence, then two 256-byte records.
// Each record: presence, reserved, reserved, confidence + 21 xyz float32
// landmarks (little-endian), for a total datagram size of 520 bytes.
static bool decodeH2PKHand(const unsigned char* record, Hand& out) {
    out = Hand{};
    out.present = record[0] != 0;
    out.confidence = float(record[3]) / 255.0f;
    if (!out.present) return true;

    float lm[21][3]{};
    std::memcpy(lm, record + 4, sizeof(lm));
    for(int i=0;i<21;++i) out.landmarks[i]=glm::vec3(lm[i][0],lm[i][1],lm[i][2]);
    out.indexTipX=std::clamp(lm[8][0],0.0f,1.0f);
    out.indexTipY=std::clamp(lm[8][1],0.0f,1.0f);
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
    std::cout << "H2PK one-hand interaction receiver listening on UDP " << HAND_PORT << "\n";

    unsigned char packet[1024];
    while (running) {
        const ssize_t n = recvfrom(fd, packet, sizeof(packet), 0, nullptr, nullptr);
        if (n < 0) {
            if (!running) break;
            continue; // timeout or transient receive error
        }
        if (n != 520 || std::memcmp(packet, "H2PK", 4) != 0) continue;
        lastHandDataMs.store(networkNowMs());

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
// A loaded glTF/FBX/OBJ model: its meshes plus its bounding box.
struct Model {
    std::vector<Mesh> meshes;
    glm::vec3 lo{0.0f}, hi{0.0f}, center{0.0f};
    float scale=1.0f;          // 1.15 / largest side (lamp normalisation)
    std::string path;
    bool loaded() const { return !meshes.empty(); }
};
Model lampModel, mallModel;   // mallModel: assets/models/mall.glb, the rich wish world
// The lamp code predates Model; these names refer to the lamp.
std::vector<Mesh>& meshes=lampModel.meshes;
glm::vec3& modelCenter=lampModel.center;
glm::vec3& modelLo=lampModel.lo;
glm::vec3& modelHi=lampModel.hi;
float& modelScale=lampModel.scale;
std::vector<GLuint> ownedMaterialTextures;
std::unordered_map<std::string,GLuint> textureCache;
std::string gTextureBaseDir;   // folder of the model being loaded (external textures)
std::string gTextureModel;     // file of the model being loaded: embedded names like *0 repeat between models
float gMaxAniso=0.0f;

GLuint uploadEmbeddedTexture(const aiScene* scene, const aiString& path, bool srgb){
    const std::string key=gTextureModel+"|"+path.C_Str()+(srgb?"#srgb":"#linear");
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
        std::string file=path.C_Str();
        std::replace(file.begin(),file.end(),'\\','/');
        decoded=stbi_load((gTextureBaseDir+file).c_str(),&w,&h,&channels,4);
        if(!decoded) decoded=stbi_load(file.c_str(),&w,&h,&channels,4);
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

bool loadModel(const std::string& path,Model& out){
    out=Model{}; out.path=path;
    const size_t slash=path.find_last_of('/');
    gTextureBaseDir=slash==std::string::npos?std::string():path.substr(0,slash+1);
    gTextureModel=path;
    std::vector<Mesh>& meshes=out.meshes;
    Assimp::Importer importer;
    const aiScene* scene=importer.ReadFile(path,
        aiProcess_Triangulate|aiProcess_GenSmoothNormals|aiProcess_CalcTangentSpace|
        aiProcess_JoinIdenticalVertices|aiProcess_PreTransformVertices);
    if(!scene || !scene->mRootNode){
        std::cerr<<"Could not load "<<path<<": "<<importer.GetErrorString()<<"\n";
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
        if(meshes.size()<=8) std::cout<<"Mesh material: base="<<(mesh.hasBaseColor?"YES":"NO")
                 <<" MR="<<(mesh.hasMetallicRoughness?"YES":"NO")
                 <<" normal="<<(mesh.hasNormal?"YES":"NO")
                 <<" occlusion="<<(mesh.hasOcclusion?(mesh.occlusionInMR?"YES(in MR)":"YES"):"NO")
                 <<" emissive="<<(mesh.hasEmissive?"YES":"NO")
                 <<" alphaMode="<<mesh.alphaMode
                 <<" metallic="<<mesh.metallicFactor<<" roughness="<<mesh.roughnessFactor<<"\n";
    }
    out.lo=lo; out.hi=hi;
    out.center=(lo+hi)*0.5f;
    const float extent=std::max({hi.x-lo.x,hi.y-lo.y,hi.z-lo.z});
    out.scale=extent>0.0001f?1.15f/extent:1.0f;
    std::cout<<"Loaded "<<path<<": "<<meshes.size()<<" mesh(es), size "
             <<hi.x-lo.x<<" x "<<hi.y-lo.y<<" x "<<hi.z-lo.z<<"\n";
    gTextureBaseDir.clear(); gTextureModel.clear();
    return !meshes.empty();
}
bool loadLamp(){ return loadModel(LAMP_PATH,lampModel); }
// Finds assets/models/<name>.glb (or .gltf/.fbx/.obj/.dae) and loads it.
bool loadSceneModel(const std::string& name,Model& out){
    for(const char* ext:{".glb",".gltf",".fbx",".obj",".dae"}){
        const std::string path="assets/models/"+name+ext;
        if(std::ifstream(path).good()) return loadModel(path,out);
    }
    std::cerr<<"Scene model not added yet: assets/models/"<<name<<".glb (using the gold backdrop only)\n";
    return false;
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
GLuint bgProgram=0,flatProgram=0,smokeProgram=0,bgTexture=0,bgVao=0,bgVbo=0,flatVao=0,flatVbo=0;
GLuint smokeVao=0,smokeQuadVbo=0,smokeInstancesVbo=0;
GLuint handOcclusionProgram=0,handMaskTexture=0,virtualDepthTexture=0;
GLuint handOcclusionDepthFbo=0,handDepthW=0,handDepthH=0;
GLuint occlusionDepthProgram=0;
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
    glGenTextures(1,&handMaskTexture); glBindTexture(GL_TEXTURE_2D,handMaskTexture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glGenTextures(1,&virtualDepthTexture); glBindTexture(GL_TEXTURE_2D,virtualDepthTexture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glGenVertexArrays(1,&emptyVao);
}
struct SmokeInstance {
    float cx,cy,sx,sy,r,g,b,a,seed;
};
void initSmokeRenderer(){
    smokeProgram=makeProgram(smokeVS,smokeFS);
    const float quad[]={-1,-1,0,0, 1,-1,1,0, 1,1,1,1, -1,-1,0,0, 1,1,1,1, -1,1,0,1};
    glGenVertexArrays(1,&smokeVao); glBindVertexArray(smokeVao);
    glGenBuffers(1,&smokeQuadVbo); glBindBuffer(GL_ARRAY_BUFFER,smokeQuadVbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof(quad),quad,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,4*sizeof(float),(void*)(2*sizeof(float)));
    glGenBuffers(1,&smokeInstancesVbo); glBindBuffer(GL_ARRAY_BUFFER,smokeInstancesVbo);
    glBufferData(GL_ARRAY_BUFFER,378*sizeof(SmokeInstance),nullptr,GL_STREAM_DRAW);
    constexpr GLsizei stride=sizeof(SmokeInstance);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2,2,GL_FLOAT,GL_FALSE,stride,(void*)offsetof(SmokeInstance,cx)); glVertexAttribDivisor(2,1);
    glEnableVertexAttribArray(3); glVertexAttribPointer(3,2,GL_FLOAT,GL_FALSE,stride,(void*)offsetof(SmokeInstance,sx)); glVertexAttribDivisor(3,1);
    glEnableVertexAttribArray(4); glVertexAttribPointer(4,4,GL_FLOAT,GL_FALSE,stride,(void*)offsetof(SmokeInstance,r)); glVertexAttribDivisor(4,1);
    glEnableVertexAttribArray(5); glVertexAttribPointer(5,1,GL_FLOAT,GL_FALSE,stride,(void*)offsetof(SmokeInstance,seed)); glVertexAttribDivisor(5,1);
    glBindVertexArray(0);
}
void rect(float x,float y,float w,float h,glm::vec4 color){
    glUseProgram(flatProgram);
    glUniform2f(glGetUniformLocation(flatProgram,"offset"),x,y);
    glUniform2f(glGetUniformLocation(flatProgram,"size"),w,h);
    glUniform4fv(glGetUniformLocation(flatProgram,"color"),1,glm::value_ptr(color));
    glBindVertexArray(flatVao); glDrawArrays(GL_TRIANGLE_FAN,0,4);
}
// Compact 5x7 glyphs for the wish cards and placeholder mission labels.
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
const std::array<const char*,7> glyph(char ch){
    switch(ch){
        case 'A': return {"01110","10001","10001","11111","10001","10001","10001"};
        case 'B': return {"11110","10001","10001","11110","10001","10001","11110"};
        case 'C': return {"01111","10000","10000","10000","10000","10000","01111"};
        case 'E': return {"11111","10000","10000","11110","10000","10000","11111"};
        case 'H': return {"10001","10001","10001","11111","10001","10001","10001"};
        case 'I': return {"11111","00100","00100","00100","00100","00100","11111"};
        case 'L': return {"10000","10000","10000","10000","10000","10000","11111"};
        case 'N': return {"10001","11001","10101","10101","10011","10001","10001"};
        case 'O': return {"01110","10001","10001","10001","10001","10001","01110"};
        case 'P': return {"11110","10001","10001","11110","10000","10000","10000"};
        case 'R': return {"11110","10001","10001","11110","10100","10010","10001"};
        case 'S': return {"01111","10000","10000","01110","00001","00001","11110"};
        case 'T': return {"11111","00100","00100","00100","00100","00100","00100"};
        case 'D': return {"11110","10001","10001","10001","10001","10001","11110"};
        case 'K': return {"10001","10010","10100","11000","10100","10010","10001"};
        case 'M': return {"10001","11011","10101","10101","10001","10001","10001"};
        case 'V': return {"10001","10001","10001","10001","10001","01010","00100"};
        case 'W': return {"10001","10001","10001","10101","10101","10101","01010"};
        case 'F': return {"11111","10000","10000","11110","10000","10000","10000"};
        case 'G': return {"01111","10000","10000","10111","10001","10001","01111"};
        case 'J': return {"00111","00010","00010","00010","00010","10010","01100"};
        case 'Q': return {"01110","10001","10001","10001","10101","10010","01101"};
        case 'U': return {"10001","10001","10001","10001","10001","10001","01110"};
        case 'X': return {"10001","10001","01010","00100","01010","10001","10001"};
        case 'Y': return {"10001","10001","01010","00100","00100","00100","00100"};
        case 'Z': return {"11111","00001","00010","00100","01000","10000","11111"};
        case '!': return {"00100","00100","00100","00100","00100","00000","00100"};
        case '.': return {"00000","00000","00000","00000","00000","01100","01100"};
        case '-': return {"00000","00000","00000","11111","00000","00000","00000"};
        case '/': return {"00001","00001","00010","00100","01000","10000","10000"};
        default: return {"00000","00000","00000","00000","00000","00000","00000"};
    }
}
void drawText(const std::string& text,float x,float y,float s,glm::vec4 c){
    for(char ch:text){
        if(ch>='0'&&ch<='9'){ drawDigit(ch-'0',x,y,s,c); x+=6*s; continue; }
        const auto rows=glyph(ch);
        for(int r=0;r<7;++r) for(int col=0;col<5;++col)
            if(rows[r][col]=='1') rect(x+col*s,y-r*s,s*.8f,s*.8f,c);
        x+=6*s;
    }
}
void drawCenteredText(const std::string& text,float centerX,float y,float s,glm::vec4 c){
    drawText(text,centerX-float(text.size())*6*s*.5f,y,s,c);
}

// Story audio clips. Drop the files into assets/audio/ as 16/24/32-bit PCM or
// float WAV; any sample rate and mono or stereo are accepted.
//   1.wav          plays while the smoke covers the whole screen.
//   wish_rich.wav  plays when the rich (mall) scene starts.
// Each cue accepts a few spellings of its file name.
enum class SoundCue : size_t { Narration1=0, WishRich=1 };
const std::array<std::vector<std::string>,2> SOUND_PATHS={{
    {"assets/audio/1.wav"},
    {"assets/audio/wish_rich.wav","assets/audio/wish rich.wav","assets/audio/wishrich.wav","assets/audio/wish-rich.wav"},
}};
struct AudioClip { std::vector<int16_t> stereo44100; };

class AsyncAudioPlayer {
public:
    ~AsyncAudioPlayer(){ stop(); }
    void loadAssets(){
        for(size_t i=0;i<SOUND_PATHS.size();++i){
            std::string found;
            for(const auto& candidate:SOUND_PATHS[i]) if(std::ifstream(candidate).good()){ found=candidate; break; }
            if(found.empty()) std::cerr<<"Audio not added yet: "<<SOUND_PATHS[i].front()<<" (that moment stays silent)\n";
            else if(!loadWav(found,clips[i])) std::cerr<<"Audio asset unsupported or unreadable: "<<found<<" (use a PCM WAV)\n";
            else { ready[i]=true; std::cout<<"Loaded audio "<<found<<"\n"; }
        }
        anyReady=std::any_of(ready.begin(),ready.end(),[](bool r){ return r; });
    }
    // Length of a loaded clip in seconds, or 0 if the clip is missing.
    float duration(SoundCue cue) const {
        const size_t i=static_cast<size_t>(cue);
        return i<ready.size()&&ready[i]?float(clips[i].stereo44100.size()/2)/44100.0f:0.0f;
    }
    void start(){ if(anyReady&&!worker.joinable()) worker=std::thread(&AsyncAudioPlayer::run,this); }
    void play(SoundCue cue){
        const size_t i=static_cast<size_t>(cue);
        if(i>=ready.size()||!ready[i]) return;
        { std::lock_guard<std::mutex> lock(mutex); pending.push_back(i); }
        wake.notify_one();
    }
    void stop(){
        { std::lock_guard<std::mutex> lock(mutex); stopping=true; }
        wake.notify_all();
        if(worker.joinable()) worker.join();
    }
private:
    static uint16_t u16(const std::vector<uint8_t>& b,size_t i){ return uint16_t(b[i])|(uint16_t(b[i+1])<<8); }
    static uint32_t u32(const std::vector<uint8_t>& b,size_t i){ return uint32_t(b[i])|(uint32_t(b[i+1])<<8)|(uint32_t(b[i+2])<<16)|(uint32_t(b[i+3])<<24); }
    static bool loadWav(const std::string& path,AudioClip& out){
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        if(!file) return false;
        const auto length=file.tellg();
        if(length<44) return false;
        std::vector<uint8_t> bytes(static_cast<size_t>(length));
        file.seekg(0); file.read(reinterpret_cast<char*>(bytes.data()),length);
        if(!file||std::memcmp(bytes.data(),"RIFF",4)!=0||std::memcmp(bytes.data()+8,"WAVE",4)!=0) return false;
        uint16_t format=0,channels=0,bits=0; uint32_t rate=0;
        size_t dataOffset=0,dataSize=0;
        for(size_t at=12;at+8<=bytes.size();){
            const uint32_t chunk=u32(bytes,at+4); const size_t body=at+8;
            if(body+chunk>bytes.size()) return false;
            if(std::memcmp(bytes.data()+at,"fmt ",4)==0&&chunk>=16){
                format=u16(bytes,body); channels=u16(bytes,body+2); rate=u32(bytes,body+4); bits=u16(bytes,body+14);
            }else if(std::memcmp(bytes.data()+at,"data",4)==0){ dataOffset=body; dataSize=chunk; }
            at=body+chunk+(chunk&1u);
        }
        if((format!=1&&format!=3)||(channels<1||channels>2)||rate<8000||rate>192000||!dataSize) return false;
        if(!((format==1&&(bits==8||bits==16||bits==24||bits==32))||(format==3&&bits==32))) return false;
        const size_t bytesPerSample=bits/8, frameBytes=bytesPerSample*channels;
        if(frameBytes==0||dataSize<frameBytes) return false;
        const size_t srcFrames=dataSize/frameBytes;
        const size_t dstFrames=std::max<size_t>(1,static_cast<size_t>(std::llround(double(srcFrames)*44100.0/double(rate))));
        auto sample=[&](size_t frame,int channel){
            const size_t offset=dataOffset+frame*frameBytes+std::min<size_t>(channel,channels-1)*bytesPerSample;
            if(format==3){ float value=0; std::memcpy(&value,bytes.data()+offset,4); return std::clamp(value,-1.0f,1.0f); }
            if(bits==8) return (float(bytes[offset])-128.0f)/128.0f;
            if(bits==16){ const int16_t v=static_cast<int16_t>(u16(bytes,offset)); return float(v)/32768.0f; }
            if(bits==24){ int32_t v=int32_t(bytes[offset])|(int32_t(bytes[offset+1])<<8)|(int32_t(bytes[offset+2])<<16); if(v&0x800000) v|=~0xffffff; return float(v)/8388608.0f; }
            const int32_t v=static_cast<int32_t>(u32(bytes,offset)); return float(double(v)/2147483648.0);
        };
        out.stereo44100.resize(dstFrames*2);
        for(size_t i=0;i<dstFrames;++i){
            const double src=double(i)*double(rate)/44100.0;
            const size_t lo=std::min<size_t>(static_cast<size_t>(src),srcFrames-1), hi=std::min(lo+1,srcFrames-1);
            const float mix=float(src-double(lo));
            for(int ch=0;ch<2;++ch){
                const int inCh=channels==1?0:ch;
                const float v=sample(lo,inCh)*(1.0f-mix)+sample(hi,inCh)*mix;
                out.stereo44100[i*2+ch]=static_cast<int16_t>(std::clamp(v,-1.0f,1.0f)*32767.0f);
            }
        }
        return true;
    }
    struct Voice { size_t clip=0,frame=0; };
    void run(){
        snd_pcm_t* pcm=nullptr;
        int rc=snd_pcm_open(&pcm,"default",SND_PCM_STREAM_PLAYBACK,0);
        if(rc<0){ std::cerr<<"Audio output unavailable: "<<snd_strerror(rc)<<"\n"; return; }
        rc=snd_pcm_set_params(pcm,SND_PCM_FORMAT_S16_LE,SND_PCM_ACCESS_RW_INTERLEAVED,2,44100,1,60000);
        if(rc<0){ std::cerr<<"Audio device setup failed: "<<snd_strerror(rc)<<"\n"; snd_pcm_close(pcm); return; }
        constexpr size_t frames=512;
        std::array<int,frames*2> mixed{};
        std::array<int16_t,frames*2> output{};
        std::vector<Voice> voices;
        while(true){
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait_for(lock,std::chrono::milliseconds(4),[&]{return stopping||!pending.empty();});
                while(!pending.empty()){ voices.push_back({pending.front(),0}); pending.pop_front(); }
                if(stopping) break;
            }
            if(voices.empty()) continue;
            mixed.fill(0);
            for(auto it=voices.begin();it!=voices.end();){
                const auto& clip=clips[it->clip].stereo44100;
                const size_t available=clip.size()/2-it->frame, count=std::min(frames,available);
                for(size_t f=0;f<count;++f){ mixed[f*2]+=clip[(it->frame+f)*2]; mixed[f*2+1]+=clip[(it->frame+f)*2+1]; }
                it->frame+=count;
                if(it->frame>=clip.size()/2) it=voices.erase(it); else ++it;
            }
            for(size_t i=0;i<output.size();++i) output[i]=static_cast<int16_t>(std::clamp(mixed[i],-32768,32767));
            snd_pcm_sframes_t written=snd_pcm_writei(pcm,output.data(),frames);
            if(written<0){ rc=snd_pcm_recover(pcm,static_cast<int>(written),1); if(rc<0) std::cerr<<"Audio playback error: "<<snd_strerror(rc)<<"\n"; }
        }
        snd_pcm_drop(pcm); snd_pcm_close(pcm);
    }
    std::array<AudioClip,2> clips;
    std::array<bool,2> ready{};
    bool anyReady=false,stopping=false;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<size_t> pending;
    std::thread worker;
};

// Listens to the default microphone for the sharp click of a finger snap.
// A snap is a very short, bright transient: the high-passed loudness of one
// ~6 ms block jumps far above both the background level and the block before.
// Set TWGW_SNAP_THRESHOLD (default 0.03) lower if snaps are missed, higher if
// claps or talking trigger it. Press D in the app to see the live mic level.
class SnapListener {
public:
    ~SnapListener(){ stop(); }
    void start(){ if(!worker.joinable()) worker=std::thread(&SnapListener::run,this); }
    void stop(){ stopping=true; if(worker.joinable()) worker.join(); }
    // Only snaps heard while armed count, so the story audio cannot trigger it.
    std::atomic<bool> armed{false};
    std::atomic<bool> available{false};
    std::atomic<uint32_t> snapCount{0};
    std::atomic<float> level{0.0f};
private:
    void run(){
        float threshold=0.03f;
        if(const char* v=std::getenv("TWGW_SNAP_THRESHOLD")){
            const float parsed=std::strtof(v,nullptr);
            if(parsed>0.0f) threshold=parsed;
        }
        snd_pcm_t* pcm=nullptr;
        int rc=snd_pcm_open(&pcm,"default",SND_PCM_STREAM_CAPTURE,0);
        if(rc<0){ std::cerr<<"Microphone unavailable ("<<snd_strerror(rc)<<"): snap by sound disabled\n"; return; }
        rc=snd_pcm_set_params(pcm,SND_PCM_FORMAT_S16_LE,SND_PCM_ACCESS_RW_INTERLEAVED,1,44100,1,50000);
        if(rc<0){ std::cerr<<"Microphone setup failed ("<<snd_strerror(rc)<<"): snap by sound disabled\n"; snd_pcm_close(pcm); return; }
        available=true;
        std::cout<<"Listening for finger snaps on the default microphone\n";
        constexpr snd_pcm_uframes_t frames=256;
        std::array<int16_t,frames> buffer{};
        float noiseFloor=0.01f, previousRms=0.0f, lastSample=0.0f;
        auto lastSnap=std::chrono::steady_clock::now()-std::chrono::seconds(10);
        while(!stopping){
            const snd_pcm_sframes_t n=snd_pcm_readi(pcm,buffer.data(),frames);
            if(n<0){
                if(snd_pcm_recover(pcm,static_cast<int>(n),1)<0){ std::cerr<<"Microphone read failed\n"; break; }
                continue;
            }
            if(n==0) continue;
            double energy=0.0; float peak=0.0f;
            for(snd_pcm_sframes_t i=0;i<n;++i){
                const float x=float(buffer[i])/32768.0f;
                const float bright=x-lastSample; lastSample=x;   // first difference keeps the click, drops hum/voice body
                energy+=double(bright)*bright; peak=std::max(peak,std::abs(x));
            }
            const float rms=float(std::sqrt(energy/double(n)));
            level=rms;
            const auto now=std::chrono::steady_clock::now();
            const bool onset=rms>threshold && rms>noiseFloor*8.0f && rms>previousRms*3.0f && peak>0.12f;
            if(onset && armed && now-lastSnap>std::chrono::milliseconds(600)){
                lastSnap=now; ++snapCount;
            }
            // Background level: drops quickly, rises slowly so a snap does not raise it.
            noiseFloor=rms<noiseFloor?noiseFloor*0.8f+rms*0.2f:noiseFloor*0.998f+rms*0.002f;
            noiseFloor=std::max(noiseFloor,0.0005f);
            previousRms=rms;
        }
        snd_pcm_drop(pcm); snd_pcm_close(pcm);
        available=false;
    }
    std::atomic<bool> stopping{false};
    std::thread worker;
};

// ------------------------------------------------------------ game state ---
enum class MissionId { TheRichLife, TheCoolLife };
// WaitSnap -> Lamp -> Smoke -> Choices -> TheCoolLife / TheRichLife
// RichGameOver: all hearts lost in the rich wish.
enum class Stage { WaitSnap, Lamp, Smoke, Choices, TheRichLife, TheCoolLife, MissionComplete, RichGameOver };
Stage stage=Stage::WaitSnap;
MissionId chosenMission=MissionId::TheRichLife;
OneEuroFilter handXFilters[2],handYFilters[2];
OneEuroFilter landmarkXFilters[2][21],landmarkYFilters[2][21];
HandCursorState handCursors[2];
auto stageStart=std::chrono::steady_clock::now();
glm::vec2 lampScreen(.5f,.55f);
glm::vec3 lampPos(0.0f);
float lampAngle=0.0f,lampScale=1.0f;
int danceStep=0, stableFingerCount=0;
auto sceneStart=std::chrono::steady_clock::now();   // when the current wish world began
bool sceneGameStarted=false;                          // set by the start snap after the intro
std::chrono::steady_clock::time_point sceneGoAt{};    // when "GO!" was shown
// Last tracked hand, so the glowing hand fades out instead of vanishing.
std::array<glm::vec3,21> lastHandLandmarks{};
std::chrono::steady_clock::time_point lastHandSeenAt{};
float spawnAccumulator=0.0f, handSpeed=0.0f;
std::chrono::steady_clock::time_point stableGestureSince{};
std::chrono::steady_clock::time_point gestureFeedbackUntil{};
glm::vec2 previousInteractionPoint(0.5f);
bool havePreviousInteractionPoint=false;
std::string debugGesture="NONE";
bool collisionTouched=false;
std::array<glm::vec2,4> smoothedMarkerCorners{};
std::array<glm::vec2,4> targetRubCorners{};
bool haveRubRegion=false;
uint32_t rubRegionSequence=0;
std::chrono::steady_clock::time_point rubRegionLastSeen{},rubRegionReacquired{};
// Hand-over-marker (cover) detection.
float coverFraction=0.0f;
std::chrono::steady_clock::time_point coverSince{};
// Smoke: when the full-screen smoke starts to clear (seconds after it began).
float smokeFadeStart=SMOKE_COVER_SECONDS+SMOKE_MIN_HOLD_SECONDS;
bool smokeAudioStarted=false;
// Wish selection: hand must rest on a box; a box only counts after the hand
// has been seen outside it, so a hand already there when the wishes appear
// does not pick it by accident.
int wishHover=-1;
std::array<bool,2> wishArmed{false,false};
std::chrono::steady_clock::time_point wishHoverSince{};
// Camera finger-snap gesture (thumb + middle finger pinch, then fast release).
bool snapPinched=false;
std::chrono::steady_clock::time_point snapPinchSeen{};

float secondsSince(std::chrono::steady_clock::time_point t){
    return std::chrono::duration<float>(std::chrono::steady_clock::now()-t).count();
}
bool pointInMarkerQuad(glm::vec2 p,const std::array<glm::vec2,4>& q){
    float sign=0.0f;
    for(int i=0;i<4;++i){
        const glm::vec2 a=q[i],b=q[(i+1)%4],d=b-a;
        const float side=d.x*(p.y-a.y)-d.y*(p.x-a.x);
        if(std::abs(side)<1e-6f) continue;
        if(sign==0.0f) sign=side;
        else if(sign*side<0.0f) return false;
    }
    return sign!=0.0f;
}
// Share (0..1) of the marker quad hidden by the hand. The hand area is the
// convex hull of its 21 landmarks, grown a little because the real hand is
// wider than its skeleton. Coordinates are corrected for screen aspect.
float markerCoverFraction(const std::array<glm::vec3,21>& landmarks,
                          const std::array<glm::vec2,4>& quad,float aspect){
    std::vector<glm::vec2> pts; pts.reserve(21);
    glm::vec2 centroid(0.0f);
    for(const auto& l:landmarks){ pts.emplace_back(l.x*aspect,l.y); centroid+=pts.back(); }
    centroid/=float(pts.size());
    for(auto& p:pts) p=centroid+(p-centroid)*1.18f;
    std::sort(pts.begin(),pts.end(),[](glm::vec2 a,glm::vec2 b){ return a.x<b.x||(a.x==b.x&&a.y<b.y); });
    auto cross=[](glm::vec2 o,glm::vec2 a,glm::vec2 b){ return (a.x-o.x)*(b.y-o.y)-(a.y-o.y)*(b.x-o.x); };
    std::vector<glm::vec2> hull(pts.size()*2);
    size_t k=0;
    for(size_t i=0;i<pts.size();++i){
        while(k>=2&&cross(hull[k-2],hull[k-1],pts[i])<=0.0f) --k;
        hull[k++]=pts[i];
    }
    for(size_t i=pts.size()-1,t=k+1;i>0;--i){
        while(k>=t&&cross(hull[k-2],hull[k-1],pts[i-1])<=0.0f) --k;
        hull[k++]=pts[i-1];
    }
    hull.resize(k>0?k-1:0);
    if(hull.size()<3) return 0.0f;
    auto insideHull=[&](glm::vec2 p){
        for(size_t i=0;i<hull.size();++i)
            if(cross(hull[i],hull[(i+1)%hull.size()],p)<0.0f) return false;
        return true;
    };
    constexpr int N=6;
    int covered=0;
    for(int r=0;r<N;++r) for(int c=0;c<N;++c){
        const float u=(float(c)+.5f)/N, v=(float(r)+.5f)/N;
        glm::vec2 p=glm::mix(glm::mix(quad[0],quad[1],u),glm::mix(quad[3],quad[2],u),v);
        p.x*=aspect;
        if(insideHull(p)) ++covered;
    }
    return float(covered)/float(N*N);
}
// Smoke pours out of the lamp spout, fills the screen by SMOKE_COVER_SECONDS,
// stays thick until fadeStart, then clears over SMOKE_FADE_SECONDS.
void drawSmoke(float time,glm::vec2 origin,float heightToWidth,float fadeStart){
    if(time<0.0f||time>fadeStart+SMOKE_FADE_SECONDS) return;
    auto random01=[](int n){ const float v=std::sin(float(n)*12.9898f+78.233f)*43758.5453f; return v-std::floor(v); };
    const float expansion=1.0f-(1.0f-std::clamp(time/1.8f,0.0f,1.0f))*(1.0f-std::clamp(time/1.8f,0.0f,1.0f));
    const float fill=std::clamp((time-.55f)/1.25f,0.0f,1.0f);
    const float coverage=fill*fill*(3.0f-2.0f*fill);
    float opacity=1.0f;
    if(time>=.5f&&time<1.8f) opacity=glm::mix(.96f,.82f,(time-.5f)/1.3f);
    else if(time>=1.8f&&time<fadeStart) opacity=.98f;
    else if(time>=fadeStart) { const float d=std::clamp((time-fadeStart)/SMOKE_FADE_SECONDS,0.0f,1.0f); opacity=.98f*(1.0f-d*d*(3.0f-2.0f*d)); }
    std::vector<SmokeInstance> particles; particles.reserve(378);
    for(int row=0;row<9;++row) for(int col=0;col<14;++col){
        const int id=row*14+col;
        const float rnd=random01(id+1), angle=float(id)*2.39996323f+time*(.35f+rnd*.8f);
        const float radius=(.025f+.98f*expansion)*std::sqrt(.15f+.85f*rnd);
        const glm::vec2 radial=origin+glm::vec2(std::cos(angle),std::sin(angle))*radius;
        const glm::vec2 target(-1.08f+float(col)*(2.16f/13.0f)+(random01(id+103)-.5f)*.11f,
                                -1.08f+float(row)*(2.16f/8.0f)+(random01(id+207)-.5f)*.11f);
        glm::vec2 center=glm::mix(radial,target,coverage);
        center+=glm::vec2(std::sin(time*2.6f+id*.71f),std::cos(time*2.1f+id*.49f))*(.012f+.045f*(1.0f-coverage));
        const float baseRadius=glm::mix(.055f,.30f,expansion)*(0.68f+random01(id+301)*.64f);
        for(int layer=0;layer<3;++layer){
            const float layerScale=layer==0?1.32f:(layer==1?1.0f:.72f);
            const float layerAlpha=layer==0?.40f:(layer==1?.39f:.32f);
            const float jitter=random01(id+401+layer*71);
            const glm::vec2 layerCenter=center+glm::vec2(jitter-.5f,random01(id+503+layer*43)-.5f)*(.035f+.035f*(1.0f-coverage));
            const float r=baseRadius*layerScale;
            const float shade=.72f+random01(id+601+layer*37)*.22f;
            particles.push_back({layerCenter.x,layerCenter.y,r*heightToWidth,r,
                shade*.91f,shade*.95f,shade,opacity*layerAlpha*(.74f+jitter*.26f),random01(id+701+layer*13)});
        }
    }
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(smokeProgram);
    glUniform1f(glGetUniformLocation(smokeProgram,"elapsed"),time);
    glBindVertexArray(smokeVao); glBindBuffer(GL_ARRAY_BUFFER,smokeInstancesVbo);
    glBufferSubData(GL_ARRAY_BUFFER,0,static_cast<GLsizeiptr>(particles.size()*sizeof(SmokeInstance)),particles.data());
    glDrawArraysInstanced(GL_TRIANGLES,0,6,static_cast<GLsizei>(particles.size()));
    glBindVertexArray(0); glDisable(GL_BLEND);
}
// The two wish boxes, in NDC (x, y = bottom-left corner; w, h). Box 0 is
// wish 1 (cool), box 1 is wish 2 (rich). They sit left and right of centre so
// the hand can reach them without passing over the lamp.
struct WishBox { MissionId mission; float x,y,w,h; const char* number; const char* word;
                 glm::vec4 fill,text; };
const std::array<WishBox,2> WISH_BOXES={{
    {MissionId::TheCoolLife,-.88f,-.34f,.70f,.62f,"1.","COOL!",glm::vec4(.12f,.20f,.38f,.92f),glm::vec4(.88f,.94f,1,1)},
    {MissionId::TheRichLife, .18f,-.34f,.70f,.62f,"2.","RICH!",glm::vec4(.38f,.22f,.06f,.92f),glm::vec4(1,.91f,.72f,1)},
}};
bool insideWishBox(const WishBox& b,glm::vec2 uv){
    const float x=uv.x*2.0f-1.0f, y=1.0f-uv.y*2.0f;
    return x>=b.x&&x<=b.x+b.w&&y>=b.y&&y<=b.y+b.h;
}
// fadeIn 0..1; hovered = box index under the hand (-1 none); progress 0..1 dwell.
void drawChoices(float fadeIn,int hovered,float progress){
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    const float a=std::clamp(fadeIn,0.0f,1.0f);
    drawCenteredText("MAKE A WISH",0.0f,.62f,.016f,glm::vec4(1,.93f,.62f,a));
    for(int i=0;i<2;++i){
        const WishBox& b=WISH_BOXES[i];
        const bool hot=i==hovered;
        const float grow=hot?.02f:0.0f;
        glm::vec4 border=hot?glm::vec4(1,.95f,.55f,a):glm::vec4(1,1,1,.55f*a);
        rect(b.x-.012f-grow,b.y-.012f-grow,b.w+.024f+2*grow,b.h+.024f+2*grow,border);
        glm::vec4 fill=b.fill; fill.a*=a;
        rect(b.x-grow,b.y-grow,b.w+2*grow,b.h+2*grow,fill);
        const float cx=b.x+b.w*.5f;
        glm::vec4 text=b.text; text.a*=a;
        drawCenteredText(b.number,cx,b.y+b.h-.07f,.012f,text);
        drawCenteredText("I WANT TO BE",cx,b.y+b.h*.62f,.0085f,text);
        drawCenteredText(b.word,cx,b.y+b.h*.40f,.017f,text);
        if(hot){   // dwell progress bar along the bottom of the box
            rect(b.x+.04f,b.y+.05f,b.w-.08f,.035f,glm::vec4(0,0,0,.45f*a));
            rect(b.x+.04f,b.y+.05f,(b.w-.08f)*std::clamp(progress,0.0f,1.0f),.035f,glm::vec4(1,.95f,.55f,a));
        }
    }
    drawCenteredText("HOLD YOUR HAND ON A WISH",0.0f,-.52f,.0085f,glm::vec4(1,1,1,.9f*a));
    glDisable(GL_BLEND);
}
// Short centred instruction near the bottom of the screen.
void drawPrompt(const std::string& text,float pulseTime){
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    const float s=.011f, w=float(text.size())*6*s+.08f;
    rect(-w*.5f,-.86f,w,.15f,glm::vec4(.02f,.015f,.04f,.72f));
    const float glow=.75f+.25f*std::sin(pulseTime*3.0f);
    drawCenteredText(text,0.0f,-.75f,s,glm::vec4(1,.92f,.62f,glow));
    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
}
// ============================================================ wish scenes ===
// After a wish is chosen the camera feed is replaced by a world drawn entirely
// in fragment shaders: a disco (cool wish) or a shopping mall (rich wish).
// Only the player's hand is cut out of the camera image and drawn into it.
//
// Rich wish: Egyptian pound notes fall from the top; catch them with your
// hand. Each note that reaches the bottom costs one of 3 hearts. Optional:
// pictures in assets/textures/money/ (.png/.jpg) replace the drawn notes.

constexpr int RICH_HEARTS=3;
constexpr int RICH_GOAL=15;

// Full-screen backdrop: the whole wish world, drawn per pixel.
//   mode 0  disco: dark room with a beat-lit dance floor
//   mode 1  mall: a cool evening glow with soft, colourful out-of-focus shop lights
// introTime (seconds since the wish began) switches the lights on one by one.
const char* sceneBackdropFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform float time, aspect, introTime; uniform int mode;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
vec3 hue(float h){ return 0.5+0.5*cos(6.2831*(h+vec3(0.0,0.33,0.67))); }
float noise(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){ float v=0.0,a=0.5; for(int i=0;i<4;i++){ v+=a*noise(p); p*=2.03; a*=0.5; } return v; }

// Mall palette: fresh shop-light colours (teal, coral, lavender, mint, sky, pink).
vec3 shopColor(float h){
    vec3 c[6]=vec3[](vec3(0.20,0.80,0.82),vec3(1.00,0.48,0.45),vec3(0.66,0.56,1.00),
                     vec3(0.45,0.90,0.60),vec3(0.40,0.66,1.00),vec3(1.00,0.58,0.82));
    return c[int(h*6.0)%6];
}
void main(){
    vec2 uv=vec2(Tex.x,1.0-Tex.y);
    vec3 col;
    if(mode==0){
        col=mix(vec3(0.02,0.0,0.05),vec3(0.09,0.02,0.16),uv.y);
        float horizon=0.42;
        if(uv.y<horizon){
            float z=0.16/max(horizon-uv.y,0.002);
            vec2 fp=vec2((uv.x-0.5)*aspect*z*2.0,z)*1.3;
            vec2 cell=floor(fp), f=fract(fp);
            float h=hash(cell+floor(time*2.0)*17.0);
            h*=step(hash(cell*1.7)*1.4+0.5,introTime);   // tiles light up during the intro
            float edge=smoothstep(0.0,0.07,min(min(f.x,f.y),min(1.0-f.x,1.0-f.y)));
            vec3 tile=hue(h)*(0.15+1.1*step(0.5,h))*edge;
            col=mix(col,tile,exp(-z*0.10)*smoothstep(9.0,3.5,z));
        }
    }else{
        col=mix(vec3(0.26,0.30,0.44),vec3(0.06,0.06,0.16),uv.y);      // cool evening glow
        for(int i=0;i<20;i++){                                         // out-of-focus shop lights
            vec2 c=vec2(hash(vec2(i,1.0)),0.35+0.62*hash(vec2(i,2.0)));
            c.x+=0.015*sin(time*0.3+float(i));
            float r=0.025+0.05*hash(vec2(i,3.0));
            float on=smoothstep(0.3+float(i)*0.07,0.6+float(i)*0.07,introTime);   // lights switch on in turn
            float b=smoothstep(r,r*0.6,length((uv-c)*vec2(aspect,1.0)));
            col+=b*shopColor(hash(vec2(i,5.0)))*0.30*on;
        }
    }
    Frag=vec4(col,1.0);
}
)";

// Additive light layer over the world (beams, sparkles, daylight, dust).
const char* sceneLightsFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform float time, aspect, intensity, introTime; uniform int mode;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
vec3 hue(float h){ return 0.5+0.5*cos(6.2831*(h+vec3(0.0,0.33,0.67))); }
void main(){
    vec2 uv=vec2(Tex.x,1.0-Tex.y), p=vec2(uv.x*aspect,uv.y);
    vec3 col=vec3(0.0);
    if(mode==0){
        float beat=0.7+0.3*pow(max(0.0,sin(time*6.2831*1.0)),6.0);
        for(int i=0;i<6;i++){                       // sweeping spotlight beams
            float fi=float(i);
            vec2 o=vec2((0.08+0.168*fi)*aspect,1.04);
            float a=-1.5708+0.7*sin(time*(0.45+0.11*fi)+fi*1.9);
            vec2 dir=vec2(cos(a),sin(a)), d=p-o;
            float along=dot(d,dir);
            if(along<=0.0) continue;
            float across=abs(d.x*dir.y-d.y*dir.x);
            float width=0.012+along*0.11;
            float on=smoothstep(0.7+fi*0.18,0.8+fi*0.18,introTime);   // beams switch on in turn
            col+=hue(fi*0.17+time*0.05)*exp(-pow(across/width,2.0)*2.0)*exp(-along*0.8)*0.5*beat*on;
        }
        vec2 g=p*28.0, id=floor(g), f=fract(g)-0.5;  // mirror-ball sparkles
        float h=hash(id);
        float tw=pow(max(0.0,sin(time*3.0+h*40.0)),24.0)*step(0.8,h);
        col+=tw*smoothstep(0.28,0.0,length(f))*hue(h)*1.3*smoothstep(1.8,2.3,introTime);
    }else{
        vec2 d=p-vec2(0.22*aspect,1.3);              // sun rays
        float ang=atan(d.x,-d.y);
        float rays=(0.5+0.5*sin(ang*23.0+sin(time*0.3)*2.0))*(0.5+0.5*sin(ang*9.0-time*0.2));
        col+=vec3(0.85,0.92,1.0)*rays*exp(-length(d)*1.0)*0.22*smoothstep(1.2,2.2,introTime);   // cool daylight
        vec2 g=(p+vec2(0.0,time*0.035))*22.0, id=floor(g), f=fract(g)-0.5;   // gold dust
        float h=hash(id);
        col+=hue(h*7.0)*(0.5+0.5*sin(time*2.0+h*30.0))*step(0.9,h)*smoothstep(0.13,0.0,length(f))*0.6;   // colourful sparkles
    }
    Frag=vec4(col*intensity,1.0);
}
)";

// The player's hand, cut out of the camera image with a soft glowing rim.
const char* handCutoutFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform sampler2D cameraTex, handMaskTex;
uniform vec2 texel; uniform vec3 rimColor; uniform float opacity;
void main(){
    // 7x7 taps spread wide: grows the mask a little past the landmark
    // silhouette so the whole real hand comes through, with a soft edge.
    float cov=0.0;
    for(int y=-3;y<=3;y++) for(int x=-3;x<=3;x++)
        cov+=step(0.25,texture(handMaskTex,Tex+vec2(x,y)*texel*2.4).r);
    cov/=49.0;
    if(cov<0.02) discard;
    float rim=clamp(cov*(1.0-cov)*4.0,0.0,1.0);
    vec3 cam=texture(cameraTex,Tex).rgb;
    cam=mix(cam,cam*1.15+0.04,0.5);                 // lift the hand so it reads in dark scenes
    vec3 col=mix(cam,rimColor,rim*0.8);
    Frag=vec4(col,max(smoothstep(0.10,0.45,cov),rim)*opacity);
}
)";

// Glowing "magic" hand drawn straight from the 21 tracked landmarks: rounded
// bones plus a palm, a translucent fill and a bright aura. It needs no camera
// mask, so the hand stays visible in the scene even when the cut-out drops out.
const char* glowHandFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform vec2 pts[21];            // landmarks in screen uv (y down)
uniform float aspect, time, opacity; uniform vec3 glowColor;
float segment(vec2 p,vec2 a,vec2 b){
    vec2 pa=p-a, ba=b-a;
    return length(pa-ba*clamp(dot(pa,ba)/max(dot(ba,ba),1e-6),0.0,1.0));
}
void main(){
    vec2 p=vec2(Tex.x*aspect,Tex.y);
    vec2 P[21];
    for(int i=0;i<21;i++) P[i]=vec2(pts[i].x*aspect,pts[i].y);
    float palm=max(length(P[5]-P[17]),0.02);
    float r=palm*0.16;                                   // finger thickness
    const int A[21]=int[](0,1,2,3,0,5,6,7,5,9,10,11,9,13,14,15,13,17,18,19,0);
    const int B[21]=int[](1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,17);
    float d=1e3;
    for(int i=0;i<21;i++){
        float taper=(B[i]%4==0)?0.8:1.0;                 // thinner towards the fingertips
        d=min(d,segment(p,P[A[i]],P[B[i]])-r*taper);
    }
    // Palm: distance to the polygon 0-1-5-9-13-17.
    const int PALM[6]=int[](0,1,5,9,13,17);
    vec2 c=(P[0]+P[5]+P[9]+P[13]+P[17])/5.0;
    float inside=1.0;
    for(int i=0;i<6;i++){
        vec2 a=P[PALM[i]], b=P[PALM[(i+1)%6]];
        vec2 e=b-a, n=normalize(vec2(e.y,-e.x));
        if(dot(n,c-a)<0.0) n=-n;
        if(dot(n,p-a)<0.0) inside=0.0;
        d=min(d,segment(p,a,b)-r*0.6);
    }
    if(inside>0.5) d=min(d,-r);
    float fill=smoothstep(0.004,-0.004,d);
    float aura=exp(-max(d,0.0)/(palm*0.22))*(1.0-fill);
    float shimmer=0.75+0.25*sin(time*6.0+(p.x+p.y)*40.0);
    float tips=0.0;
    for(int i=4;i<=20;i+=4) tips+=exp(-pow(length(p-P[i])/(r*1.6),2.0));
    vec3 col=glowColor*(fill*0.55*shimmer+aura*0.9+tips*0.8)+vec3(1.0)*tips*0.35;
    float a=clamp(fill*0.45+aura*0.75+tips*0.6,0.0,1.0)*opacity;
    if(a<0.01) discard;
    Frag=vec4(col,a);
}
)";

// Entering a wish world: a white flash, then a glowing ring opens the world
// from the centre while warp streaks rush outward.
const char* sceneIntroFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform float t, aspect; uniform vec3 tint;
float hash(float n){ return fract(sin(n)*43758.5453); }
void main(){
    vec2 p=(Tex-0.5)*vec2(aspect,1.0);
    float d=length(p), ang=atan(p.y,p.x);
    float k=clamp(t/1.5,0.0,1.0);
    float radius=(1.0-pow(1.0-k,3.0))*(0.5*length(vec2(aspect,1.0))+0.15);
    float outside=smoothstep(radius-0.02,radius+0.02,d);
    float ring=exp(-pow((d-radius)/0.025,2.0))*(1.0-k*0.6);
    float seg=floor(ang*30.0);                        // warp streaks
    float streak=step(0.75,hash(seg))*smoothstep(0.0,0.6,d)*pow(fract(d*1.6-t*2.5+hash(seg+3.0)),6.0)*(1.0-k);
    vec3 veil=tint*0.12;
    vec3 col=veil*outside+tint*ring*2.0+vec3(1.0)*streak*0.8;
    float a=max(max(outside*(1.0-k*0.3),ring),streak*0.8);
    float flash=exp(-t*7.0);                          // white flash at the start
    col=mix(col,vec3(1.0),flash); a=max(a,flash);
    Frag=vec4(col,clamp(a,0.0,1.0));
}
)";

// Hearts (shape 0) and sparkles (shape 1) on a unit quad.
const char* spriteVS = R"(
#version 460 core
layout(location=0) in vec2 p;
uniform vec2 offset, size;
out vec2 UV;
void main(){ UV=p; gl_Position=vec4(p*size+offset,0.0,1.0); }
)";
const char* spriteFS = R"(
#version 460 core
in vec2 UV; out vec4 Frag;
uniform int shape; uniform vec4 color; uniform float fill;
float dot2(vec2 v){ return dot(v,v); }
float sdHeart(vec2 p){
    p.x=abs(p.x);
    if(p.y+p.x>1.0) return sqrt(dot2(p-vec2(0.25,0.75)))-sqrt(2.0)/4.0;
    return sqrt(min(dot2(p-vec2(0.0,1.0)),dot2(p-0.5*max(p.x+p.y,0.0))))*sign(p.x-p.y);
}
void main(){
    if(shape==0){
        vec2 p=vec2((UV.x-0.5)*1.5,UV.y*1.4-0.22);
        float d=sdHeart(p), aa=fwidth(d)*1.2;
        float inside=1.0-smoothstep(-aa,aa,d);
        float outline=1.0-smoothstep(0.0,aa*1.5,abs(d)-0.03);
        vec3 full=mix(vec3(0.70,0.02,0.10),vec3(1.0,0.32,0.42),UV.y);
        full+=vec3(0.7)*smoothstep(0.13,0.0,length(p-vec2(-0.22,0.70)));
        vec3 c=mix(vec3(0.16,0.14,0.18),full,fill);
        vec3 col=mix(c,vec3(1.0),outline*(1.0-inside*0.6));
        Frag=vec4(col,max(inside*(0.45+0.55*fill),outline)*color.a);
    }else{
        vec2 p=UV*2.0-1.0; float r=length(p);
        float star=max(0.0,1.0-abs(p.x)*9.0)*max(0.0,1.0-abs(p.y))+max(0.0,1.0-abs(p.y)*9.0)*max(0.0,1.0-abs(p.x));
        float a=clamp(star+exp(-r*r*7.0)*0.7,0.0,1.0)*(1.0-smoothstep(0.85,1.0,r));
        Frag=vec4(color.rgb,a*color.a);
    }
}
)";

// Full-screen tint toward the edges (red flash when a bill is missed).
const char* vignetteFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform vec4 color;
void main(){
    float v=smoothstep(0.22,0.75,length((Tex-0.5)*vec2(1.25,1.0)));
    Frag=vec4(color.rgb,v*color.a);
}
)";

// Falling money: one instanced quad per note. It spins and flips about its
// vertical axis like paper fluttering down; the flip also shades it and shows
// the back of the note.
const char* moneyVS = R"(
#version 460 core
layout(location=0) in vec2 corner;          // -1..1
layout(location=1) in vec4 centerHalf;      // centre (NDC), half width, half height
layout(location=2) in vec4 motion;          // spin, flip angle, alpha, note type
uniform float aspect; uniform vec2 shadowOffset;
out vec2 UV; out float Shade; out float Alpha; flat out int NoteType;
void main(){
    NoteType=int(motion.w+0.5);
    float f=cos(motion.y);
    float fx=sign(f+1e-4)*max(abs(f),0.14);
    vec2 local=corner*centerHalf.zw;
    local.x*=fx;
    local.y*=1.0+0.10*corner.x*sin(motion.y);   // fake perspective while turning
    float c=cos(motion.x), s=sin(motion.x);
    vec2 r=vec2(c*local.x-s*local.y,s*local.x+c*local.y);
    gl_Position=vec4(centerHalf.xy+vec2(r.x/aspect,r.y)+shadowOffset,0.0,1.0);
    // On the back side the quad is mirrored; mirror the picture back so it reads.
    UV=vec2((fx<0.0?-corner.x:corner.x)*0.5+0.5,0.5-corner.y*0.5);
    Shade=f; Alpha=motion.z;
}
)";
const char* moneyFS = R"(
#version 460 core
in vec2 UV; in float Shade; in float Alpha; flat in int NoteType; out vec4 Frag;
uniform sampler2D moneyTex; uniform bool useTexture, shadowPass;
const float NOTE_ASPECT=2.2;

// 5x7 bitmap font, one uint per row (bit 4 = left column).
// 0-9 Western digits, 10 ٠  11 ١  12 ٢  13 ٥ (Arabic-Indic), 14 E  15 G  16 P
const uint FONT[17*7]=uint[](
    14u,17u,19u,21u,25u,17u,14u,   4u,12u,4u,4u,4u,4u,14u,   14u,17u,1u,2u,4u,8u,31u,
    30u,1u,1u,14u,1u,1u,30u,       2u,6u,10u,18u,31u,2u,2u,  31u,16u,16u,30u,1u,1u,30u,
    14u,16u,16u,30u,17u,17u,14u,   31u,1u,2u,4u,8u,8u,8u,    14u,17u,17u,14u,17u,17u,14u,
    14u,17u,17u,15u,1u,1u,14u,
    0u,0u,4u,10u,4u,0u,0u,         4u,4u,4u,4u,4u,4u,4u,     17u,18u,28u,16u,16u,16u,16u,
    0u,14u,17u,17u,17u,14u,0u,
    31u,16u,16u,30u,16u,16u,31u,   15u,16u,16u,23u,17u,17u,15u,  30u,17u,17u,30u,16u,16u,16u);
float glyph(int g,vec2 p){                 // p: 0..1 inside the cell, y down
    if(p.x<0.0||p.x>=1.0||p.y<0.0||p.y>=1.0) return 0.0;
    uint bits=FONT[g*7+int(p.y*7.0)];
    return float((bits>>uint(4-int(p.x*5.0)))&1u);
}
// Draws a number (Western or Arabic-Indic digits) with its top-left at o, height h.
float number(vec2 q,vec2 o,float h,int value,bool arabic){
    int digits[3]; int n=0;
    if(value>=100){ digits[0]=value/100; digits[1]=(value/10)%10; digits[2]=value%10; n=3; }
    else { digits[0]=value/10; digits[1]=value%10; n=2; }
    float w=h*5.0/7.0, ink=0.0;
    for(int i=0;i<n;i++){
        int d=digits[i];
        int g=arabic?(d==0?10:d==1?11:d==2?12:13):d;
        ink=max(ink,glyph(g,(q-o-vec2(float(i)*w*1.25,0.0))/vec2(w,h)));
    }
    return ink;
}
float word(vec2 q,vec2 o,float h,int a,int b,int c){
    float w=h*5.0/7.0;
    return max(max(glyph(a,(q-o)/vec2(w,h)),glyph(b,(q-o-vec2(w*1.25,0))/vec2(w,h))),
               glyph(c,(q-o-vec2(w*2.5,0))/vec2(w,h)));
}
float box(vec2 q,vec2 c,vec2 r){ vec2 d=abs(q-c)-r; return step(max(d.x,d.y),0.0); }
float tri(vec2 q,vec2 base,float halfW,float hgt){   // upright triangle, y down
    float y=(base.y-q.y)/hgt;
    return step(0.0,y)*step(y,1.0)*step(abs(q.x-base.x),halfW*(1.0-y));
}
// Mosque: dome, drum and two minarets.
float mosque(vec2 q,vec2 c,float s){
    float m=step(length((q-c-vec2(0.0,-0.02*s))/vec2(1.0,1.1)),0.16*s)*step(q.y,c.y);
    m=max(m,box(q,c+vec2(0.0,0.06*s),vec2(0.22*s,0.06*s)));
    m=max(m,box(q,c+vec2(0.0,0.11*s),vec2(0.34*s,0.04*s)));
    for(int i=-1;i<=1;i+=2){
        vec2 mc=c+vec2(float(i)*0.30*s,-0.04*s);
        m=max(m,box(q,mc,vec2(0.025*s,0.19*s)));
        m=max(m,tri(q,mc-vec2(0.0,0.19*s),0.035*s,0.08*s));
    }
    m=max(m,box(q,c+vec2(0.0,-0.20*s),vec2(0.006*s,0.04*s)));   // finial
    return m;
}
float pyramids(vec2 q,vec2 base,float s){
    return max(max(tri(q,base,0.30*s,0.30*s),tri(q,base+vec2(0.36*s,0.0),0.22*s,0.22*s)),
               tri(q,base+vec2(-0.30*s,0.0),0.16*s,0.16*s));
}
void main(){
    vec4 c;
    if(useTexture) c=texture(moneyTex,UV);
    else{
        // Stylised Egyptian pound notes: 10, 20, 50, 100, 200.
        const int VALUE[5]=int[](10,20,50,100,200);
        const vec3 TINT[5]=vec3[](vec3(0.86,0.36,0.34),vec3(0.30,0.62,0.40),vec3(0.80,0.50,0.26),
                                  vec3(0.28,0.48,0.74),vec3(0.52,0.56,0.28));
        int type=clamp(NoteType,0,4);
        vec3 tint=TINT[type];
        bool back=Shade<0.0;
        vec2 q=vec2(UV.x*NOTE_ASPECT,UV.y);           // note space, y down, 0..2.2 x 0..1
        vec3 paper=mix(vec3(0.97,0.95,0.88),tint,0.30);
        vec3 ink=tint*0.45;
        // Guilloche: interfering rosette waves.
        vec2 rc=vec2(back?0.6:1.55,0.5);
        float r=length(q-rc), a=atan(q.y-rc.y,q.x-rc.x);
        float lines=abs(sin(r*70.0+sin(a*8.0)*2.5));
        paper=mix(paper,mix(paper,tint,0.6),smoothstep(0.25,0.0,lines)*0.35);
        float waves=abs(sin(q.y*55.0+sin(q.x*9.0)*3.0));
        paper=mix(paper,tint*0.9,smoothstep(0.12,0.0,waves)*0.18);
        // Frame.
        float e=min(min(q.x,NOTE_ASPECT-q.x),min(q.y,1.0-q.y));
        paper=mix(paper,ink,step(e,0.035)*0.85);
        paper=mix(paper,ink,step(abs(e-0.06),0.006)*0.7);
        // Watermark oval (left on the front, right on the back).
        vec2 wc=vec2(back?1.75:0.42,0.5);
        float oval=length((q-wc)/vec2(0.26,0.34));
        paper=mix(paper,vec3(0.98,0.97,0.93),smoothstep(1.0,0.9,oval)*0.75);
        paper=mix(paper,ink,smoothstep(0.03,0.0,abs(oval-1.0))*0.6);
        // Security thread.
        paper=mix(paper,vec3(0.35,0.35,0.38),step(abs(q.x-(back?1.38:0.82)),0.012)*step(0.5,fract(q.y*9.0))*0.8);
        int v=VALUE[type];
        float digitsW=(v>=100?3.0:2.0)*1.25*5.0/7.0;   // number width per unit of height
        float txt=0.0, art=0.0;
        if(!back){
            art=mosque(q,vec2(1.30,0.50),0.95);
            txt=max(txt,number(q,vec2(0.12,0.10),0.16,v,false));
            txt=max(txt,number(q,vec2(NOTE_ASPECT-0.10-0.22*digitsW,0.68),0.22,v,false));
            txt=max(txt,word(q,vec2(0.12,0.78),0.11,14,15,16));      // "EGP"
        }else{
            // Back: pyramids and sun; numerals on the left, clear of the
            // watermark, which is on the right on this side.
            art=max(pyramids(q,vec2(1.10,0.80),0.8),step(length(q-vec2(1.28,0.30)),0.06));
            txt=max(txt,number(q,vec2(0.14,0.12),0.16,v,true));
            txt=max(txt,number(q,vec2(0.14,0.64),0.22,v,true));
        }
        paper=mix(paper,ink*1.15,art*0.75);
        paper=mix(paper,ink*0.8,txt);
        c=vec4(paper,1.0);
    }
    if(c.a*Alpha<0.02) discard;
    if(shadowPass){ Frag=vec4(0.0,0.0,0.0,c.a*Alpha*0.35); return; }
    float light=(0.55+0.45*abs(Shade))*(Shade<0.0?0.85:1.0);
    float glint=pow(max(0.0,1.0-abs(Shade-0.92)*7.0),2.0)*0.30;
    Frag=vec4(c.rgb*light+glint,c.a*Alpha);
}
)";

GLuint sceneBackdropProgram=0, sceneLightsProgram=0, handCutoutProgram=0,
       spriteProgram=0, vignetteProgram=0, moneyProgram=0, glowHandProgram=0, sceneIntroProgram=0;
constexpr float SCENE_INTRO_SECONDS=2.4f;   // ring reveal + lights switching on
constexpr float SCENE_GO_SECONDS=0.9f;      // "GO!" after the start snap
GLuint moneyVao=0, moneyQuadVbo=0, moneyInstanceVbo=0;
struct MoneyTexture { GLuint id=0; float aspect=2.2f; };
std::vector<MoneyTexture> moneyTextures;

constexpr float SCENE_SIZE=10.0f;   // scene models are scaled so their largest side is this
// Free-look camera inside a scene model, in the model's normalised space
// (largest side SCENE_SIZE, floor at y=0, centred on x/z). Saved per scene in
// assets/models/<name>.cam as "x y z yaw pitch fov" (degrees).
struct SceneCamera { glm::vec3 pos{0.0f,1.6f,0.0f}; float yaw=0.0f, pitch=-4.0f, fov=60.0f; };
SceneCamera mallCamera;

glm::mat4 sceneModelMatrix(const Model& m){
    const glm::vec3 size=m.hi-m.lo;
    const float extent=std::max({size.x,size.y,size.z,1e-4f});
    const float s=SCENE_SIZE/extent;
    return glm::scale(glm::mat4(1.0f),glm::vec3(s))*
           glm::translate(glm::mat4(1.0f),glm::vec3(-m.center.x,-m.lo.y,-m.center.z));
}
SceneCamera defaultSceneCamera(const Model& m){
    SceneCamera cam;
    if(m.loaded()){
        const glm::vec3 size=m.hi-m.lo;
        const float extent=std::max({size.x,size.y,size.z,1e-4f});
        cam.pos=glm::vec3(0.0f,std::max(0.2f,size.y*SCENE_SIZE/extent*0.3f),0.0f);
    }
    return cam;
}
std::string sceneCameraFile(const char* name){ return std::string("assets/models/")+name+".cam"; }
void loadSceneCamera(const char* name,const Model& m,SceneCamera& cam){
    cam=defaultSceneCamera(m);
    std::ifstream in(sceneCameraFile(name));
    SceneCamera c;
    if(in>>c.pos.x>>c.pos.y>>c.pos.z>>c.yaw>>c.pitch>>c.fov){ cam=c; std::cout<<"Loaded camera "<<sceneCameraFile(name)<<"\n"; }
}
void saveSceneCamera(const char* name,const SceneCamera& c){
    std::ofstream out(sceneCameraFile(name));
    out<<c.pos.x<<" "<<c.pos.y<<" "<<c.pos.z<<" "<<c.yaw<<" "<<c.pitch<<" "<<c.fov<<"\n";
    std::cout<<"Saved "<<sceneCameraFile(name)<<": "<<c.pos.x<<" "<<c.pos.y<<" "<<c.pos.z
             <<" yaw "<<c.yaw<<" pitch "<<c.pitch<<" fov "<<c.fov<<"\n";
}
glm::vec3 sceneCameraForward(const SceneCamera& c,float extraYawDeg){
    const float y=glm::radians(c.yaw+extraYawDeg), p=glm::radians(c.pitch);
    return glm::vec3(std::sin(y)*std::cos(p),std::sin(p),-std::cos(y)*std::cos(p));
}

void loadMoneyTextures(){
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    const std::filesystem::path dir="assets/textures/money";
    if(std::filesystem::is_directory(dir,ec))
        for(const auto& e:std::filesystem::directory_iterator(dir,ec)) files.push_back(e.path());
    if(std::filesystem::is_directory("assets/textures",ec))
        for(const auto& e:std::filesystem::directory_iterator("assets/textures",ec))
            if(e.path().filename().string().rfind("money",0)==0&&e.is_regular_file()) files.push_back(e.path());
    std::sort(files.begin(),files.end());
    for(const auto& file:files){
        std::string ext=file.extension().string();
        std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char ch){ return std::tolower(ch); });
        if(ext!=".png"&&ext!=".jpg"&&ext!=".jpeg") continue;
        int w=0,h=0,n=0;
        stbi_uc* pixels=stbi_load(file.string().c_str(),&w,&h,&n,4);
        if(!pixels){ std::cerr<<"Could not read money picture "<<file<<"\n"; continue; }
        MoneyTexture t; t.aspect=float(w)/float(std::max(h,1));
        glGenTextures(1,&t.id); glBindTexture(GL_TEXTURE_2D,t.id);
        glPixelStorei(GL_UNPACK_ALIGNMENT,1);
        glTexImage2D(GL_TEXTURE_2D,0,GL_SRGB8_ALPHA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        if(gMaxAniso>1.0f) glTexParameterf(GL_TEXTURE_2D,0x84FE,std::min(8.0f,gMaxAniso));
        stbi_image_free(pixels);
        moneyTextures.push_back(t);
        std::cout<<"Loaded money picture "<<file.string()<<" ("<<w<<"x"<<h<<")\n";
    }
    if(moneyTextures.empty()) std::cerr<<"No money pictures in assets/textures/money/ yet (using built-in bills)\n";
}

void initScenes(){
    sceneBackdropProgram=makeProgram(backgroundVS,sceneBackdropFS);
    sceneLightsProgram=makeProgram(backgroundVS,sceneLightsFS);
    handCutoutProgram=makeProgram(backgroundVS,handCutoutFS);
    vignetteProgram=makeProgram(backgroundVS,vignetteFS);
    spriteProgram=makeProgram(spriteVS,spriteFS);
    moneyProgram=makeProgram(moneyVS,moneyFS);
    glowHandProgram=makeProgram(backgroundVS,glowHandFS);
    sceneIntroProgram=makeProgram(backgroundVS,sceneIntroFS);
    const float quad[]={-1,-1, 1,-1, 1,1, -1,-1, 1,1, -1,1};
    glGenVertexArrays(1,&moneyVao); glBindVertexArray(moneyVao);
    glGenBuffers(1,&moneyQuadVbo); glBindBuffer(GL_ARRAY_BUFFER,moneyQuadVbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof(quad),quad,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,2*sizeof(float),(void*)0);
    glGenBuffers(1,&moneyInstanceVbo); glBindBuffer(GL_ARRAY_BUFFER,moneyInstanceVbo);
    glBufferData(GL_ARRAY_BUFFER,64*8*sizeof(float),nullptr,GL_STREAM_DRAW);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1,4,GL_FLOAT,GL_FALSE,8*sizeof(float),(void*)0); glVertexAttribDivisor(1,1);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2,4,GL_FLOAT,GL_FALSE,8*sizeof(float),(void*)(4*sizeof(float))); glVertexAttribDivisor(2,1);
    glBindVertexArray(0);
}

// Lights for one PBR draw of a scene model.
struct SceneLights {
    glm::vec3 keyDir,keyColor,fillDir,fillColor,rimDir,rimColor,envTint;
    float envIntensity=1.0f, exposure=1.0f;
};
void drawSceneModel(const Model& m,const glm::mat4& model,const glm::mat4& view,
                    const glm::mat4& projection,const glm::vec3& cameraPos,const SceneLights& L){
    glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
    glUseProgram(modelProgram.id);
    glUniformMatrix4fv(modelProgram("model"),1,GL_FALSE,glm::value_ptr(model));
    glUniformMatrix4fv(modelProgram("view"),1,GL_FALSE,glm::value_ptr(view));
    glUniformMatrix4fv(modelProgram("projection"),1,GL_FALSE,glm::value_ptr(projection));
    glUniformMatrix4fv(modelProgram("lightVP"),1,GL_FALSE,glm::value_ptr(glm::mat4(1.0f)));
    glUniform3fv(modelProgram("cameraPos"),1,glm::value_ptr(cameraPos));
    glUniform3fv(modelProgram("keyDir"),1,glm::value_ptr(L.keyDir));
    glUniform3fv(modelProgram("fillDir"),1,glm::value_ptr(L.fillDir));
    glUniform3fv(modelProgram("rimDir"),1,glm::value_ptr(L.rimDir));
    glUniform3fv(modelProgram("keyColor"),1,glm::value_ptr(L.keyColor));
    glUniform3fv(modelProgram("fillColor"),1,glm::value_ptr(L.fillColor));
    glUniform3fv(modelProgram("rimColor"),1,glm::value_ptr(L.rimColor));
    glUniform1i(modelProgram("shadowsOn"),0);
    glUniform3fv(modelProgram("envTint"),1,glm::value_ptr(L.envTint));
    glUniform1f(modelProgram("envIntensity"),L.envIntensity);
    glUniform1f(modelProgram("exposure"),L.exposure);
    glUniform1f(modelProgram("prefilterMaxLod"),float(PREF_LEVELS-1));
    glUniform1f(modelProgram("shadowTexel"),1.0f/float(SHADOW_SIZE));
    glUniform1f(modelProgram("shadowWorldTexel"),0.01f);
    const char* samplers[]={"baseColorMap","metallicRoughnessMap","normalMap","occlusionMap","emissiveMap",
                            "irradianceMap","prefilterMap","brdfLUT","shadowMap"};
    for(int i=0;i<9;++i) glUniform1i(modelProgram(samplers[i]),i);
    glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.irradiance);
    glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.prefilter);
    glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,ibl.brdf);
    glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D,shadowTex);
    auto bindTex=[](int unit,GLuint tex){ glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,tex); };
    for(int pass=0;pass<2;++pass){
        const bool blendPass=pass==1;
        if(blendPass){ glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA); glDepthMask(GL_FALSE); }
        for(const Mesh& mesh:m.meshes){
            if((mesh.alphaMode==2)!=blendPass) continue;
            bindTex(0,mesh.baseColorTexture); bindTex(1,mesh.metallicRoughnessTexture);
            bindTex(2,mesh.normalTexture); bindTex(3,mesh.occlusionTexture); bindTex(4,mesh.emissiveTexture);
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
            glBindVertexArray(mesh.vao); glDrawArrays(GL_TRIANGLES,0,mesh.count);
        }
        if(blendPass){ glDepthMask(GL_TRUE); glDisable(GL_BLEND); }
    }
    glActiveTexture(GL_TEXTURE0); glBindVertexArray(0);
}
// Draws the world of a wish: the shader backdrop, the mall model (rich wish), then the light layer.
void drawWishWorld(MissionId mission,float time,float introTime,int fbW,int fbH){
    const bool disco=mission==MissionId::TheCoolLife;
    const float aspect=float(fbW)/float(std::max(fbH,1));
    glDisable(GL_DEPTH_TEST);
    glUseProgram(sceneBackdropProgram);
    glUniform1f(glGetUniformLocation(sceneBackdropProgram,"time"),time);
    glUniform1f(glGetUniformLocation(sceneBackdropProgram,"aspect"),aspect);
    glUniform1i(glGetUniformLocation(sceneBackdropProgram,"mode"),disco?0:1);
    glUniform1f(glGetUniformLocation(sceneBackdropProgram,"introTime"),introTime);
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    if(!disco&&mallModel.loaded()){
        // Your mall model, warmly lit, with a slow look-around.
        const SceneCamera& cam=mallCamera;
        const float sway=4.0f*std::sin(time*.22f);
        const glm::vec3 fwd=sceneCameraForward(cam,sway);
        const glm::mat4 view=glm::lookAt(cam.pos,cam.pos+fwd,glm::vec3(0,1,0));
        const glm::mat4 proj=glm::perspective(glm::radians(cam.fov),aspect,.03f,300.0f);
        SceneLights L;
        // Plain neutral white light, so the model shows its own colours.
        L.keyDir=glm::normalize(glm::vec3(-.3f,.9f,.3f)); L.keyColor=glm::vec3(2.0f);
        L.fillDir=glm::normalize(glm::vec3(.7f,.4f,.5f)); L.fillColor=glm::vec3(.6f);
        L.rimDir=glm::normalize(glm::vec3(.2f,.5f,-.8f)); L.rimColor=glm::vec3(.5f);
        L.envTint=glm::vec3(1.0f); L.envIntensity=.8f;
        L.exposure=.70f*std::min(1.0f,introTime/1.2f);   // the mall fades in during the intro
        glClear(GL_DEPTH_BUFFER_BIT);
        drawSceneModel(mallModel,sceneModelMatrix(mallModel),view,proj,cam.pos,L);
    }
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND); glBlendFunc(GL_ONE,GL_ONE);
    glUseProgram(sceneLightsProgram);
    glUniform1f(glGetUniformLocation(sceneLightsProgram,"time"),time);
    glUniform1f(glGetUniformLocation(sceneLightsProgram,"aspect"),aspect);
    glUniform1f(glGetUniformLocation(sceneLightsProgram,"intensity"),disco?1.0f:.8f);
    glUniform1i(glGetUniformLocation(sceneLightsProgram,"mode"),disco?0:1);
    glUniform1f(glGetUniformLocation(sceneLightsProgram,"introTime"),introTime);
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
}
void drawHandCutout(GLuint maskW,GLuint maskH,glm::vec3 rim,float opacity){
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(handCutoutProgram);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,bgTexture);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,handMaskTexture);
    glUniform1i(glGetUniformLocation(handCutoutProgram,"cameraTex"),0);
    glUniform1i(glGetUniformLocation(handCutoutProgram,"handMaskTex"),1);
    glUniform2f(glGetUniformLocation(handCutoutProgram,"texel"),1.0f/float(std::max(maskW,1u)),1.0f/float(std::max(maskH,1u)));
    glUniform3fv(glGetUniformLocation(handCutoutProgram,"rimColor"),1,glm::value_ptr(rim));
    glUniform1f(glGetUniformLocation(handCutoutProgram,"opacity"),opacity);
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glActiveTexture(GL_TEXTURE0); glDisable(GL_BLEND);
}
void drawGlowHand(const std::array<glm::vec3,21>& landmarks,float aspect,float time,float opacity,glm::vec3 color){
    if(opacity<=0.01f) return;
    std::array<float,42> pts{};
    for(int i=0;i<21;++i){ pts[i*2]=landmarks[i].x; pts[i*2+1]=landmarks[i].y; }
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(glowHandProgram);
    glUniform2fv(glGetUniformLocation(glowHandProgram,"pts"),21,pts.data());
    glUniform1f(glGetUniformLocation(glowHandProgram,"aspect"),aspect);
    glUniform1f(glGetUniformLocation(glowHandProgram,"time"),time);
    glUniform1f(glGetUniformLocation(glowHandProgram,"opacity"),opacity);
    glUniform3fv(glGetUniformLocation(glowHandProgram,"glowColor"),1,glm::value_ptr(color));
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
}
void drawSceneIntro(float t,float aspect,glm::vec3 tint){
    if(t>=1.8f) return;
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(sceneIntroProgram);
    glUniform1f(glGetUniformLocation(sceneIntroProgram,"t"),t);
    glUniform1f(glGetUniformLocation(sceneIntroProgram,"aspect"),aspect);
    glUniform3fv(glGetUniformLocation(sceneIntroProgram,"tint"),1,glm::value_ptr(tint));
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
}
void drawSprite(int shape,float x,float y,float w,float h,glm::vec4 color,float fill=1.0f){
    glUseProgram(spriteProgram);
    glUniform2f(glGetUniformLocation(spriteProgram,"offset"),x,y);
    glUniform2f(glGetUniformLocation(spriteProgram,"size"),w,h);
    glUniform1i(glGetUniformLocation(spriteProgram,"shape"),shape);
    glUniform4fv(glGetUniformLocation(spriteProgram,"color"),1,glm::value_ptr(color));
    glUniform1f(glGetUniformLocation(spriteProgram,"fill"),fill);
    glBindVertexArray(flatVao); glDrawArrays(GL_TRIANGLE_FAN,0,4);
}
void drawVignette(glm::vec4 color){
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(vignetteProgram);
    glUniform4fv(glGetUniformLocation(vignetteProgram,"color"),1,glm::value_ptr(color));
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
}

// ---- Rich wish game: catch the falling money -----------------------------
struct FallingBill {
    glm::vec2 uv;                // screen position, (0,0) top-left
    float fallSpeed=.2f, swayAmount=.05f, phase=0.0f, flipSpeed=3.0f, halfHeight=.08f;
    int texture=-1;              // index into moneyTextures, -1 = drawn Egyptian note
    int noteType=0;              // 0..4 = 10, 20, 50, 100, 200 pounds
};
constexpr std::array<int,5> NOTE_VALUES={10,20,50,100,200};
struct Sparkle { glm::vec2 uv, velocity; float age=0.0f, life=.6f, size=.05f; glm::vec3 color; };
std::vector<FallingBill> bills;
std::vector<Sparkle> sparkles;
int richScore=0, richPounds=0, richHearts=RICH_HEARTS;
float billSpawnTimer=0.0f;
std::chrono::steady_clock::time_point lastMissAt{}, lastCatchAt{};
std::array<std::chrono::steady_clock::time_point,RICH_HEARTS> heartLostAt{};
std::mt19937 gameRandom{std::random_device{}()};
float random01(){ return std::uniform_real_distribution<float>(0.0f,1.0f)(gameRandom); }

void resetRichGame(){
    bills.clear(); sparkles.clear();
    richScore=0; richPounds=0; richHearts=RICH_HEARTS; billSpawnTimer=.4f;
    lastMissAt={}; lastCatchAt={}; heartLostAt={};
}
void spawnSparkles(glm::vec2 uv,int count,glm::vec3 color){
    for(int i=0;i<count;++i){
        const float a=random01()*6.2831853f, speed=.15f+random01()*.45f;
        sparkles.push_back({uv,glm::vec2(std::cos(a),std::sin(a))*speed,0.0f,.45f+random01()*.35f,
                            .03f+random01()*.04f,color});
    }
}
// Reports what happened this frame so the caller can react (stage changes).
enum class RichEvent { None, Caught, Missed };
// handPoints: all tracked landmarks (screen uv); empty when no hand is seen.
std::vector<RichEvent> updateRichGame(float dt,std::chrono::steady_clock::time_point now,
                                      const std::vector<glm::vec2>& handPoints,float aspect){
    std::vector<RichEvent> events;
    dt=std::min(dt,.1f);
    billSpawnTimer-=dt;
    if(billSpawnTimer<=0.0f&&richHearts>0){
        billSpawnTimer=std::max(.55f,1.25f-richScore*.04f)*(.8f+random01()*.4f);
        FallingBill b;
        b.uv=glm::vec2(.10f+random01()*.80f,-.12f);
        b.fallSpeed=.12f+richScore*.008f+random01()*.05f;
        b.swayAmount=.03f+random01()*.05f;
        b.phase=random01()*6.28f;
        b.flipSpeed=(random01()<.5f?-1.0f:1.0f)*(1.8f+random01()*2.4f);
        b.halfHeight=.095f+random01()*.03f;
        b.texture=moneyTextures.empty()?-1:int(random01()*moneyTextures.size())%int(moneyTextures.size());
        const float roll=random01();   // small notes are common, 200s are rare
        b.noteType=roll<.30f?0:roll<.58f?1:roll<.80f?2:roll<.94f?3:4;
        bills.push_back(b);
    }
    constexpr float CATCH_MARGIN=.035f;   // forgiving: brushing a note with any finger catches it
    for(auto it=bills.begin();it!=bills.end();){
        FallingBill& b=*it;
        b.phase+=dt;
        b.uv.y+=b.fallSpeed*dt;
        b.uv.x+=std::sin(b.phase*1.3f)*b.swayAmount*dt;
        bool remove=false;
        if(!handPoints.empty()){
            // The note as a box (in height units) around its centre; any
            // landmark inside it, plus a margin, catches the note.
            const float texAspect=b.texture>=0?moneyTextures[b.texture].aspect:2.2f;
            const float halfW=b.halfHeight*.5f*texAspect, halfH=b.halfHeight*.5f;
            bool touched=false;
            for(glm::vec2 p:handPoints)
                if(std::abs((p.x-b.uv.x)*aspect)<halfW+CATCH_MARGIN&&std::abs(p.y-b.uv.y)<halfH+CATCH_MARGIN){ touched=true; break; }
            if(touched){
                ++richScore; richPounds+=NOTE_VALUES[b.noteType]; lastCatchAt=now; remove=true;
                spawnSparkles(b.uv,16,glm::vec3(1.0f,.85f,.3f));
                events.push_back(RichEvent::Caught);
            }
        }
        if(!remove&&b.uv.y>1.10f){
            remove=true;
            if(richHearts>0){ --richHearts; heartLostAt[richHearts]=now; }
            lastMissAt=now;
            spawnSparkles(glm::vec2(b.uv.x,.97f),10,glm::vec3(1.0f,.2f,.2f));
            events.push_back(RichEvent::Missed);
        }
        it=remove?bills.erase(it):it+1;
    }
    return events;
}
void updateSparkles(float dt){
    dt=std::min(dt,.1f);
    for(auto& s:sparkles){ s.age+=dt; s.uv+=s.velocity*dt; s.velocity*=std::exp(-dt*2.5f); s.velocity.y+=.25f*dt; }
    sparkles.erase(std::remove_if(sparkles.begin(),sparkles.end(),[](const Sparkle& s){ return s.age>=s.life; }),sparkles.end());
}
void drawSparkles(float pixelAspect){
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE);
    for(const auto& s:sparkles){
        const float t=s.age/s.life, size=s.size*(1.0f-t*.5f);
        drawSprite(1,s.uv.x*2.0f-1.0f-size*pixelAspect,1.0f-s.uv.y*2.0f-size,size*2.0f*pixelAspect,size*2.0f,
                   glm::vec4(s.color,1.0f-t));
    }
    glDisable(GL_BLEND);
}
void drawBills(float aspect){
    if(bills.empty()) return;
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(moneyProgram);
    glUniform1f(glGetUniformLocation(moneyProgram,"aspect"),aspect);
    glUniform1i(glGetUniformLocation(moneyProgram,"moneyTex"),0);
    glBindVertexArray(moneyVao);
    const int groups=std::max<int>(1,static_cast<int>(moneyTextures.size()));
    for(int shadow=1;shadow>=0;--shadow){
        glUniform1i(glGetUniformLocation(moneyProgram,"shadowPass"),shadow);
        glUniform2f(glGetUniformLocation(moneyProgram,"shadowOffset"),shadow?.012f:0.0f,shadow?-.02f:0.0f);
        for(int g=0;g<groups;++g){
            const int texIndex=moneyTextures.empty()?-1:g;
            std::vector<float> data;
            for(const auto& b:bills){
                if(b.texture!=texIndex) continue;
                const float texAspect=texIndex>=0?moneyTextures[texIndex].aspect:2.2f;
                const float spin=.35f*std::sin(b.phase*1.7f);
                const float alpha=std::clamp((b.uv.y+.12f)/.12f,0.0f,1.0f);
                data.insert(data.end(),{b.uv.x*2.0f-1.0f,1.0f-b.uv.y*2.0f,b.halfHeight*texAspect,b.halfHeight,
                                        spin,b.phase*b.flipSpeed,alpha,float(b.noteType)});
            }
            if(data.empty()) continue;
            glUniform1i(glGetUniformLocation(moneyProgram,"useTexture"),texIndex>=0);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,texIndex>=0?moneyTextures[texIndex].id:0);
            glBindBuffer(GL_ARRAY_BUFFER,moneyInstanceVbo);
            glBufferData(GL_ARRAY_BUFFER,static_cast<GLsizeiptr>(data.size()*sizeof(float)),data.data(),GL_STREAM_DRAW);
            glDrawArraysInstanced(GL_TRIANGLES,0,6,static_cast<GLsizei>(data.size()/8));
        }
    }
    glBindVertexArray(0); glDisable(GL_BLEND);
}
void drawRichHud(std::chrono::steady_clock::time_point now,float pixelAspect){
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    rect(-.97f,.64f,.46f,.20f,glm::vec4(.02f,.01f,.03f,.55f));   // plates keep the HUD readable
    rect(.38f,.64f,.59f,.20f,glm::vec4(.02f,.01f,.03f,.55f));
    for(int i=0;i<RICH_HEARTS;++i){
        float size=.12f, fill=i<richHearts?1.0f:0.0f;
        if(i>=richHearts&&heartLostAt[i].time_since_epoch().count()!=0){
            const float t=std::chrono::duration<float>(now-heartLostAt[i]).count();
            fill=std::clamp(1.0f-t/.45f,0.0f,1.0f);
            size*=1.0f+.45f*std::exp(-t*5.0f)*std::abs(std::sin(t*18.0f));
        }
        const float cx=-.90f+float(i)*.13f, cy=.74f;
        drawSprite(0,cx-size*.5f*pixelAspect,cy-size*.5f,size*pixelAspect,size,glm::vec4(1.0f),fill);
    }
    const std::string pounds=std::to_string(richPounds)+" EGP";
    const std::string count=std::to_string(richScore)+"/"+std::to_string(RICH_GOAL)+" NOTES";
    drawText(pounds,.92f-float(pounds.size())*6*.012f,.80f,.012f,glm::vec4(1.0f,.92f,.5f,1.0f));
    drawText(count,.92f-float(count.size())*6*.007f,.705f,.007f,glm::vec4(1,1,1,.9f));
    glDisable(GL_BLEND);
}

// Cool wish HUD: the finger-count dance on top of the disco.
void drawCoolHud(){
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    const int required=std::min(danceStep+1,3);
    rect(-.36f,.14f,.72f,.40f,glm::vec4(.06f,.02f,.12f,.55f));
    drawCenteredText("SHOW THIS MANY FINGERS",0.0f,.47f,.009f,glm::vec4(1,1,1,.95f));
    drawDigit(required,-.035f,.33f,.025f,glm::vec4(.92f,.82f,1,1));
    for(int i=0;i<3;++i) rect(-.22f+float(i)*.18f,-.80f,.10f,.055f,
        i<danceStep?glm::vec4(.2f,1.0f,.72f,1):glm::vec4(.40f,.32f,.54f,.8f));
    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
}
// Scene title that fades out over the first seconds of a wish.
// Scene title: pops in as the ring opens, settles, then fades out.
void drawSceneTitle(MissionId mission,float time){
    const float t=time-.35f;
    if(t<0.0f) return;
    const float a=std::clamp(t/.25f,0.0f,1.0f)*std::clamp(1.0f-(t-2.6f)/.6f,0.0f,1.0f);
    if(a<=0.0f) return;
    const float pop=1.0f+.45f*std::exp(-t*5.0f)*std::cos(t*14.0f);   // springy bounce
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    const bool rich=mission==MissionId::TheRichLife;
    drawCenteredText(rich?"THE RICH LIFE":"THE COOL LIFE",0.0f,.16f+.10f*(pop-1.0f),.022f*pop,
        rich?glm::vec4(.55f,.92f,1.0f,a):glm::vec4(.85f,.70f,1.0f,a));
    drawCenteredText(rich?"CATCH THE MONEY - DONT LET IT FALL":"DANCE WITH YOUR FINGERS",0.0f,-.06f,.009f,
        glm::vec4(1,1,1,a*std::clamp((t-.4f)/.3f,0.0f,1.0f)));
    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
}
void drawNetworkStatus(bool cameraReady,bool handsReady,bool maskReady){
    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    rect(-1.0f,.89f,2.0f,.11f,glm::vec4(.015f,.015f,.025f,.78f));
    const glm::vec4 label(1,1,1,.95f);
    const glm::vec4 good(.15f,.9f,.35f,.95f), waiting(1.0f,.22f,.16f,.95f);
    drawText("CAMERA",-.94f,.965f,.0053f,label);
    rect(-.73f,.92f,.036f,.036f,cameraReady?good:waiting);
    drawText("HANDS",-.28f,.965f,.0053f,label);
    rect(-.09f,.92f,.036f,.036f,handsReady?good:waiting);
    drawText("MASK",.35f,.965f,.0053f,label);
    rect(.52f,.92f,.036f,.036f,maskReady?good:waiting);
    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
}
void drawHandCursor(int slot,const HandCursorState& cursor,
                    std::chrono::steady_clock::time_point now,bool debug,float pixelAspect){
    if(!cursor.initialized) return;
    const float lostFor=std::chrono::duration<float>(now-cursor.lastSeen).count();
    const bool tracked=lostFor<0.22f;
    if(!tracked && lostFor>0.9f) return;
    const float x=cursor.position.x*2.0f-1.0f;
    const float y=1.0f-cursor.position.y*2.0f;
    const float xRadiusScale=std::clamp(pixelAspect,0.1f,2.0f);
    const float fade=tracked?1.0f:std::clamp(1.0f-(lostFor-0.22f)/0.68f,0.0f,1.0f);
    glm::vec4 color=tracked?glm::vec4(.05f,.88f,1.0f,fade):glm::vec4(1.0f,.24f,.16f,fade);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
    const float radius=debug?.052f:.034f;
    for(int k=0;k<20;++k){
        const float angle=float(k)*6.28318530718f/20.0f;
        const float px=x+std::cos(angle)*radius*xRadiusScale;
        const float py=y+std::sin(angle)*radius;
        rect(px-.0045f*xRadiusScale,py-.0045f,.009f*xRadiusScale,.009f,color);
    }
    if(tracked){
        const glm::vec4 core=glm::vec4(.68f,.98f,1,1);
        rect(x-.009f*xRadiusScale,y-.009f,.018f*xRadiusScale,.018f,core);
        if(debug){
            rect(x-.07f*xRadiusScale,y-.0015f,.14f*xRadiusScale,.003f,color);
            rect(x-.0015f,y-.07f,.003f,.14f,color);
            drawDigit(slot+1,x+.045f*xRadiusScale,y+.035f,.006f,glm::vec4(1,1,1,1));
        }
    }else{
        rect(x-.009f*xRadiusScale,y-.009f,.018f*xRadiusScale,.018f,color);
        rect(x-.014f*xRadiusScale,y-.002f,.028f*xRadiusScale,.004f,glm::vec4(.1f,.02f,.02f,fade));
        rect(x-.002f*xRadiusScale,y-.014f,.004f*xRadiusScale,.028f,glm::vec4(.1f,.02f,.02f,fade));
        drawText("LOST",x+.04f*xRadiusScale,y+.02f,.005f,color);
    }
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
    handOcclusionProgram=makeProgram(backgroundVS,handOcclusionFS);
    occlusionDepthProgram=makeProgram(occlusionDepthVS,depthFS);
    flatProgram=makeProgram(flatVS,flatFS);
    modelProgram.id=makeProgram(modelVS,std::string(kVer)+shadowGLSL+modelFSBody);
    depthProgram.id=makeProgram(depthVS,depthFS);
    floorProgram.id=makeProgram(floorVS,std::string(kVer)+shadowGLSL+floorFSBody);
    initQuad();
    initSmokeRenderer();
    bakeEnvironment();
    initShadowMap();
    if(!loadLamp()){
        std::cerr<<"Place your original lamp at assets/models/lamp.glb before running.\n";
        glfwTerminate(); return 2;
    }
    initScenes();
    loadSceneModel("mall",mallModel);
    loadSceneCamera("mall",mallModel,mallCamera);
    loadMoneyTextures();
    AsyncAudioPlayer audio;
    audio.loadAssets();
    audio.start();
    SnapListener snapListener;
    snapListener.start();
    uint32_t seenSnapCount=0;
    std::thread cameraThread(cameraServer),handThread(handServer),markerThread(markerServer),
                occlusionThread(occlusionServer),discoveryThread(discoveryServer);

    const glm::mat4 defaultView=glm::lookAt(glm::vec3(0,0,3.2f),glm::vec3(0,0,0),glm::vec3(0,1,0));
    const glm::mat4 defaultProjection=glm::perspective(glm::radians(45.0f),
        float(WINDOW_W)/float(WINDOW_H),.05f,50.0f);
    glm::mat4 markerToWorld(1.0f);
    markerToWorld[0]=glm::vec4(1,0,0,0);   // marker +X -> world +X
    markerToWorld[1]=glm::vec4(0,0,-1,0);  // marker +Y -> world -Z
    markerToWorld[2]=glm::vec4(0,1,0,0);   // marker +Z -> world +Y
    const glm::mat4 worldToMarker=glm::inverse(markerToWorld);
    GLuint currentW=0,currentH=0;
    bool cameraReady=false;
    uint64_t uploadedFrameSequence=0;
    bool handMaskReady=false, haveUploadedOcclusion=false;
    bool showHandMaskDebug=false;
    uint32_t uploadedOcclusionSequence=0;
    GLuint maskW=0,maskH=0;
    size_t handMaskPixels=0;
    float occlusionDepth0=10.0f,occlusionDepth1=10.0f;
    std::chrono::steady_clock::time_point occlusionReceived{};
    auto lastTime=std::chrono::steady_clock::now();

    // Look-dev state.
    bool lightEstimation=true, shadowsEnabled=true, groundShadow=true, turntableOn=false;
    bool handDebugMode=false;
    float exposure=1.0f, turntableAngle=0.0f;
    glm::vec3 camTint(1.0f); float camGain=1.0f;
    float floorY=0.0f; bool floorInit=false;
    std::array<bool,GLFW_KEY_LAST+1> keyPrev{};
    bool anchoringEnabled=true;
    glm::vec3 filteredMarkerTranslation(0.0f), targetMarkerTranslation(0.0f);
    glm::quat filteredMarkerRotation(1.0f,0.0f,0.0f,0.0f);
    glm::quat targetMarkerRotation(1.0f,0.0f,0.0f,0.0f);
    bool haveFilteredPose=false;
    uint32_t filteredSequence=0;
    bool havePreviousRaw=false;
    glm::vec3 previousRawTranslation(0.0f);
    glm::quat previousRawRotation(1.0f,0.0f,0.0f,0.0f);
    std::chrono::steady_clock::time_point previousRawTime{};
    float poseFollowRate=6.0f;
    auto keyEdge=[&](int key){
        const bool d=glfwGetKey(window,key)==GLFW_PRESS;
        const bool e=d&&!keyPrev[key]; keyPrev[key]=d; return e;
    };
    auto enterStage=[&](Stage next,std::chrono::steady_clock::time_point at){
        static const char* names[]={"wait for snap","lamp","smoke","choices","rich wish","cool wish","mission complete","rich game over"};
        std::cout<<"[stage] "<<names[static_cast<int>(next)]<<"\n"<<std::flush;
        stage=next; stageStart=at;
        coverSince={}; coverFraction=0.0f; snapPinched=false;
        if(next==Stage::Smoke){
            // Hold the full-screen smoke for as long as audio 1 lasts.
            const float clip=audio.duration(SoundCue::Narration1);
            smokeFadeStart=SMOKE_COVER_SECONDS+(clip>0.0f?clip+SMOKE_AFTER_AUDIO_SECONDS:SMOKE_MIN_HOLD_SECONDS);
            smokeAudioStarted=false;
        }
        if(next==Stage::Choices){ wishHover=-1; wishArmed={false,false}; }
        if(next==Stage::TheRichLife||next==Stage::TheCoolLife){
            sceneGameStarted=false; sceneGoAt={}; sparkles.clear();
            spawnSparkles(glm::vec2(.5f),40,next==Stage::TheRichLife?glm::vec3(.6f,.95f,1.0f):glm::vec3(.9f,.6f,1.0f));
        }
        if(next==Stage::TheRichLife){
            chosenMission=MissionId::TheRichLife; sceneStart=at;
            resetRichGame();
            audio.play(SoundCue::WishRich);
        }
        if(next==Stage::TheCoolLife){
            chosenMission=MissionId::TheCoolLife; sceneStart=at;
            danceStep=0; stableFingerCount=0; stableGestureSince={};
        }
        lampScale=1.0f;
    };
    enterStage(Stage::WaitSnap,std::chrono::steady_clock::now());
    // Development shortcuts: TWGW_START=rich|cool opens a wish world directly;
    // TWGW_SCREENSHOT=file.png saves one frame after TWGW_SCREENSHOT_AFTER
    // seconds (default 3) and quits.
    if(const char* start=std::getenv("TWGW_START")){
        const std::string v=start;
        if(v=="rich") enterStage(Stage::TheRichLife,std::chrono::steady_clock::now());
        else if(v=="cool") enterStage(Stage::TheCoolLife,std::chrono::steady_clock::now());
    }
    const char* screenshotPath=std::getenv("TWGW_SCREENSHOT");
    const auto appStart=std::chrono::steady_clock::now();
    const char* shotDelay=std::getenv("TWGW_SCREENSHOT_AFTER");   // seconds, default 3
    const float screenshotAfter=shotDelay?std::max(0.5f,std::strtof(shotDelay,nullptr)):3.0f;
    seenSnapCount=snapListener.snapCount.load();

    while(!glfwWindowShouldClose(window)){
        glfwPollEvents();
        auto now=std::chrono::steady_clock::now();
        float dt=std::chrono::duration<float>(now-lastTime).count(); lastTime=now;
        collisionTouched=false;
        int fbW=WINDOW_W,fbH=WINDOW_H; glfwGetFramebufferSize(window,&fbW,&fbH);
        if(keyEdge(GLFW_KEY_M)) anchoringEnabled=!anchoringEnabled;
        if(keyEdge(GLFW_KEY_R)){
            lampPos=glm::vec3(0.0f); lampAngle=0.0f; lampScale=1.0f;
        }
        if(keyEdge(GLFW_KEY_O)) showHandMaskDebug=!showHandMaskDebug;
        const bool inWishScene=stage==Stage::TheRichLife||stage==Stage::TheCoolLife||
                               stage==Stage::MissionComplete||stage==Stage::RichGameOver;
        const bool shiftHeld=glfwGetKey(window,GLFW_KEY_LEFT_SHIFT)==GLFW_PRESS||
                             glfwGetKey(window,GLFW_KEY_RIGHT_SHIFT)==GLFW_PRESS;
        if(!shiftHeld&&keyEdge(GLFW_KEY_D)) handDebugMode=!handDebugMode;
        // In the mall: Shift + W/A/S/D/Q/E moves the camera, Shift + arrows looks
        // around, Shift + [ / ] zooms, Shift + P saves it to assets/models/mall.cam.
        if(inWishScene&&shiftHeld&&chosenMission==MissionId::TheRichLife){
            SceneCamera& cam=mallCamera;
            auto held=[&](int key){ return glfwGetKey(window,key)==GLFW_PRESS; };
            const float move=1.5f*dt, turn=45.0f*dt;
            const glm::vec3 fwd=glm::normalize(glm::vec3(std::sin(glm::radians(cam.yaw)),0.0f,-std::cos(glm::radians(cam.yaw))));
            const glm::vec3 right(-fwd.z,0.0f,fwd.x);
            if(held(GLFW_KEY_W)) cam.pos+=fwd*move;
            if(held(GLFW_KEY_S)) cam.pos-=fwd*move;
            if(held(GLFW_KEY_D)) cam.pos+=right*move;
            if(held(GLFW_KEY_A)) cam.pos-=right*move;
            if(held(GLFW_KEY_E)) cam.pos.y+=move;
            if(held(GLFW_KEY_Q)) cam.pos.y-=move;
            if(held(GLFW_KEY_LEFT)) cam.yaw-=turn;
            if(held(GLFW_KEY_RIGHT)) cam.yaw+=turn;
            if(held(GLFW_KEY_UP)) cam.pitch=std::min(cam.pitch+turn,85.0f);
            if(held(GLFW_KEY_DOWN)) cam.pitch=std::max(cam.pitch-turn,-85.0f);
            if(held(GLFW_KEY_LEFT_BRACKET)) cam.fov=std::max(cam.fov-20.0f*dt,20.0f);
            if(held(GLFW_KEY_RIGHT_BRACKET)) cam.fov=std::min(cam.fov+20.0f*dt,100.0f);
            if(keyEdge(GLFW_KEY_P)) saveSceneCamera("mall",cam);
        }

        Hand h[2]; { std::lock_guard<std::mutex> lock(handMutex); h[0]=hands[0]; h[1]=hands[1]; }
        const int64_t handSeen=lastHandDataMs.load();
        if(handSeen==0 || networkNowMs()-handSeen>250){ h[0]=Hand{}; h[1]=Hand{}; }
        const Hand rawHand=h[0];   // unfiltered, for the fast snap gesture
        for(int i=0;i<2;++i) if(h[i].present){
            const float missingFor=handCursors[i].initialized
                ?std::chrono::duration<float>(now-handCursors[i].lastSeen).count():0.0f;
            h[i].x=handXFilters[i].update(h[i].x,dt);
            h[i].y=handYFilters[i].update(h[i].y,dt);
            for(int landmark=0;landmark<21;++landmark){
                h[i].landmarks[landmark].x=landmarkXFilters[i][landmark].update(h[i].landmarks[landmark].x,dt);
                h[i].landmarks[landmark].y=landmarkYFilters[i][landmark].update(h[i].landmarks[landmark].y,dt);
            }
            h[i].indexTipX=h[i].landmarks[8].x;
            h[i].indexTipY=h[i].landmarks[8].y;
            if(handCursors[i].initialized && missingFor>0.22f && missingFor<1.5f){
                const float catchup=1.0f-std::exp(-std::max(dt,0.0f)*8.0f);
                h[i].x=glm::mix(handCursors[i].position.x,h[i].x,catchup);
                h[i].y=glm::mix(handCursors[i].position.y,h[i].y,catchup);
                handXFilters[i].filtered=h[i].x;
                handYFilters[i].filtered=h[i].y;
            }
            handCursors[i].initialized=true;
            handCursors[i].position=glm::vec2(h[i].indexTipX,h[i].indexTipY);
            handCursors[i].lastSeen=now;
        }
        MarkerPose arPose;
        { std::lock_guard<std::mutex> lock(markerMutex); arPose=latestMarkerPose; }
        const bool markerVisible=arPose.valid && arPose.visible &&
            std::chrono::duration<float>(now-arPose.lastPacket).count()<0.45f;
        if(arPose.valid&&arPose.visible&&arPose.hasCorners&&(arPose.source==1||arPose.source==2)&&
           arPose.sequence!=rubRegionSequence){
            const float age=haveRubRegion?std::chrono::duration<float>(now-rubRegionLastSeen).count():100.0f;
            if(!haveRubRegion){
                smoothedMarkerCorners=targetRubCorners=arPose.corners;
                haveRubRegion=true; rubRegionReacquired={};
            }else{
                if(age>MARKER_RUB_GRACE_SECONDS) rubRegionReacquired=now;
                targetRubCorners=arPose.corners;
            }
            rubRegionLastSeen=arPose.regionReceived;
            rubRegionSequence=arPose.sequence;
        }
        const float regionAge=haveRubRegion?std::chrono::duration<float>(now-rubRegionLastSeen).count():100.0f;
        const float regionBlend=1.0f-std::exp(-22.0f*std::max(dt,0.0f));
        if(haveRubRegion) for(int i=0;i<4;++i)
            smoothedMarkerCorners[i]=glm::mix(smoothedMarkerCorners[i],targetRubCorners[i],regionBlend);
        const bool markerRegionActive=haveRubRegion&&regionAge<MARKER_RUB_GRACE_SECONDS&&
            (rubRegionReacquired.time_since_epoch().count()==0||secondsSince(rubRegionReacquired)>.22f);
        if(arPose.valid && arPose.visible && arPose.sequence!=filteredSequence){
            const glm::quat observed=glm::normalize(glm::quat_cast(arPose.rotation));
            if(!haveFilteredPose){
                filteredMarkerTranslation=targetMarkerTranslation=arPose.translation;
                filteredMarkerRotation=targetMarkerRotation=observed;
                haveFilteredPose=true;
            }else{
                const float sampleDt=std::max(0.001f,
                    std::chrono::duration<float>(arPose.received-previousRawTime).count());
                float speed=0.0f;
                float angularSpeed=0.0f;
                if(havePreviousRaw){
                    speed=glm::length(arPose.translation-previousRawTranslation)/sampleDt;
                    const float qdot=std::clamp(std::abs(glm::dot(previousRawRotation,observed)),0.0f,1.0f);
                    angularSpeed=2.0f*std::acos(qdot)/sampleDt;
                }
                poseFollowRate=6.0f+std::clamp(std::max(speed*4.0f,angularSpeed*.45f),0.0f,18.0f);
                targetMarkerTranslation=arPose.translation;
                targetMarkerRotation=observed;
            }
            previousRawTranslation=arPose.translation;
            previousRawRotation=observed;
            previousRawTime=arPose.received;
            havePreviousRaw=true;
            filteredSequence=arPose.sequence;
        }
        if(haveFilteredPose && markerVisible){
            const float blend=1.0f-std::exp(-poseFollowRate*std::max(dt,0.0f));
            filteredMarkerTranslation=glm::mix(filteredMarkerTranslation,targetMarkerTranslation,blend);
            filteredMarkerRotation=glm::normalize(glm::slerp(
                filteredMarkerRotation,targetMarkerRotation,blend));
        }

        const bool markerAnchored=anchoringEnabled && haveFilteredPose;
        glm::mat4 view=defaultView, projection=defaultProjection;
        glm::vec3 cameraPosition(0,0,3.2f);
        if(markerAnchored){
            glm::mat4 cvToGl(1.0f); cvToGl[1][1]=-1.0f; cvToGl[2][2]=-1.0f;
            const glm::mat4 cameraFromMarker=cvToGl*
                glm::translate(glm::mat4(1.0f),filteredMarkerTranslation)*
                glm::mat4_cast(filteredMarkerRotation);
            view=cameraFromMarker*worldToMarker;
            constexpr float nearPlane=0.01f, farPlane=10.0f;
            projection=glm::mat4(0.0f);
            projection[0][0]=2.0f*arPose.fx/arPose.width;
            projection[1][1]=2.0f*arPose.fy/arPose.height;
            projection[2][0]=1.0f-2.0f*arPose.cx/arPose.width;
            projection[2][1]=2.0f*arPose.cy/arPose.height-1.0f;
            projection[2][2]=-(farPlane+nearPlane)/(farPlane-nearPlane);
            projection[2][3]=-1.0f;
            projection[3][2]=-(2.0f*farPlane*nearPlane)/(farPlane-nearPlane);
            cameraPosition=glm::vec3(glm::inverse(view)*glm::vec4(0,0,0,1));
        }

        // Debug keys (no hands needed to evaluate the look).
        // Wishes are activated only by rubbing the tracked physical marker.
        if(keyEdge(GLFW_KEY_T)){ turntableOn=!turntableOn; std::cout<<"Turntable "<<(turntableOn?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_L)){ lightEstimation=!lightEstimation; std::cout<<"Light estimation "<<(lightEstimation?"ON":"OFF")<<"\n"; }
        if(!shiftHeld&&keyEdge(GLFW_KEY_S)){ shadowsEnabled=!shadowsEnabled; std::cout<<"Shadows "<<(shadowsEnabled?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_G)){ groundShadow=!groundShadow; std::cout<<"Ground shadow "<<(groundShadow?"ON":"OFF")<<"\n"; }
        if(!shiftHeld&&glfwGetKey(window,GLFW_KEY_UP)==GLFW_PRESS)   exposure*=std::exp(dt*0.8f);
        if(!shiftHeld&&glfwGetKey(window,GLFW_KEY_DOWN)==GLFW_PRESS) exposure*=std::exp(-dt*0.8f);
        exposure=std::clamp(exposure,0.2f,4.0f);

        CameraFrame newFrame;
        {
            std::lock_guard<std::mutex> lock(frameMutex);
            if(latestFrame.sequence!=uploadedFrameSequence){
                newFrame=std::move(latestFrame);
                latestFrame.sequence=newFrame.sequence;   // keep the counter; pixels moved out
            }
        }
        if(!newFrame.rgb.empty()){
            const int w=newFrame.width, hh=newFrame.height;
            const unsigned char* pixels=newFrame.rgb.data();
            glPixelStorei(GL_UNPACK_ALIGNMENT,1);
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
            cameraReady=true;
            uploadedFrameSequence=newFrame.sequence;
        }

        OcclusionFrame newOcclusion;
        {
            std::lock_guard<std::mutex> lock(occlusionMutex);
            if(!haveUploadedOcclusion || latestOcclusionFrame.sequence!=uploadedOcclusionSequence)
                newOcclusion=latestOcclusionFrame;
        }
        if(!newOcclusion.mask.empty()){
            const int w=newOcclusion.width, hh=newOcclusion.height;
            glPixelStorei(GL_UNPACK_ALIGNMENT,1);
            glBindTexture(GL_TEXTURE_2D,handMaskTexture);
            if(static_cast<GLuint>(w)!=maskW || static_cast<GLuint>(hh)!=maskH){
                glTexImage2D(GL_TEXTURE_2D,0,GL_R8,w,hh,0,GL_RED,GL_UNSIGNED_BYTE,newOcclusion.mask.data());
                maskW=static_cast<GLuint>(w); maskH=static_cast<GLuint>(hh);
            }else glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,hh,GL_RED,GL_UNSIGNED_BYTE,newOcclusion.mask.data());
            handMaskReady=true;
            haveUploadedOcclusion=true; uploadedOcclusionSequence=newOcclusion.sequence;
            occlusionDepth0=newOcclusion.depth0; occlusionDepth1=newOcclusion.depth1;
            occlusionReceived=newOcclusion.received;
            handMaskPixels=newOcclusion.maskPixels;
        }
        if(!lightEstimation){ camTint=glm::vec3(1.0f); camGain=1.0f; }

        auto buildLampModel=[&](){
            glm::mat4 m(1.0f);
            if(markerAnchored){
                const float s=modelScale*(0.12f/1.15f)*lampScale;
                const float baseY=lampPos.y+s*(modelCenter.y-modelLo.y);
                m=glm::translate(m,glm::vec3(lampPos.x,baseY,lampPos.z));
                m=glm::rotate(m,lampAngle,glm::vec3(0,1,0));
                m=glm::scale(m,glm::vec3(s));
                m=glm::translate(m,-modelCenter);
            }else{
                const float s=modelScale*.80f*lampScale;
                m=glm::translate(m,glm::vec3(lampPos.x,lampPos.y,0.0f));
                m=glm::rotate(m,lampAngle,glm::vec3(0,0,1));
                m=glm::rotate(m,glm::radians(-12.0f)+turntableAngle,glm::vec3(0,1,0));
                m=glm::scale(m,glm::vec3(s));
                m=glm::translate(m,-modelCenter);
            }
            return m;
        };
        auto projectWorldPoint=[&](const glm::vec3& p){
            const glm::vec4 clip=projection*view*glm::vec4(p,1.0f);
            if(clip.w<=0.0001f) return glm::vec2(-10.0f);
            return glm::vec2(clip.x/clip.w*.5f+.5f,.5f-clip.y/clip.w*.5f);
        };
        auto projectedLamp=[&](){
            const glm::mat4 m=buildLampModel();
            const glm::vec3 center=glm::vec3(m*glm::vec4(modelCenter,1.0f));
            const float s=markerAnchored?modelScale*(.12f/1.15f)*lampScale:modelScale*.80f*lampScale;
            const float radius=.5f*glm::length(modelHi-modelLo)*s;
            const glm::vec3 right=glm::normalize(glm::vec3(glm::inverse(view)*glm::vec4(1,0,0,0)));
            const glm::vec2 c=projectWorldPoint(center), edge=projectWorldPoint(center+right*radius);
            return std::pair<glm::vec2,float>(c,glm::length(glm::vec2((edge.x-c.x)*fbW,(edge.y-c.y)*fbH)));
        };
        const glm::mat4 currentLampModel=buildLampModel();
        const glm::vec3 spoutWorld=glm::vec3(currentLampModel*glm::vec4(LAMP_SPOUT_MODEL,1.0f));
        glm::vec2 smokeOriginUv=projectWorldPoint(spoutWorld);
        if(smokeOriginUv.x<0.0f||smokeOriginUv.x>1.0f||smokeOriginUv.y<0.0f||smokeOriginUv.y>1.0f)
            smokeOriginUv=projectedLamp().first;
        const glm::vec2 smokeOriginNdc(2.0f*smokeOriginUv.x-1.0f,1.0f-2.0f*smokeOriginUv.y);
        const float aspect=float(fbW)/float(std::max(fbH,1));
        const bool handUsable=h[0].present&&h[0].confidence>=0.55f;

        // ---- Snap: microphone click or thumb+middle pinch-and-release --------
        // Snaps are listened for at the start of the story, to start a wish
        // game once its intro has played, and to retry after losing.
        const bool sceneWaitingForSnap=(stage==Stage::TheRichLife||stage==Stage::TheCoolLife)&&
            !sceneGameStarted&&secondsSince(sceneStart)>=SCENE_INTRO_SECONDS;
        const bool listeningForSnap=stage==Stage::WaitSnap||sceneWaitingForSnap||stage==Stage::RichGameOver;
        snapListener.armed=listeningForSnap;
        bool snapped=false;
        if(listeningForSnap){
            snapped=keyEdge(GLFW_KEY_SPACE);   // keyboard stand-in for testing
            const uint32_t micSnaps=snapListener.snapCount.load();
            if(micSnaps!=seenSnapCount){ seenSnapCount=micSnaps; snapped=true; std::cout<<"Snap heard\n"; }
            if(rawHand.present&&rawHand.confidence>=0.55f){
                auto at=[&](int i){ return glm::vec2(rawHand.landmarks[i].x*aspect,rawHand.landmarks[i].y); };
                const float palm=std::max(glm::length(at(9)-at(0)),1e-3f);
                const float gap=glm::length(at(4)-at(12))/palm;
                if(gap<0.35f){ snapPinched=true; snapPinchSeen=now; }
                else if(snapPinched){
                    if(secondsSince(snapPinchSeen)>GESTURE_SNAP_WINDOW_SECONDS) snapPinched=false;
                    else if(gap>0.80f){ snapPinched=false; snapped=true; std::cout<<"Snap gesture seen\n"; }
                }
            }else snapPinched=false;
        }else{ seenSnapCount=snapListener.snapCount.load(); snapPinched=false; }

        if(stage==Stage::WaitSnap&&snapped) enterStage(Stage::Lamp,now);
        if(sceneWaitingForSnap&&snapped){
            sceneGameStarted=true; sceneGoAt=now;
            const glm::vec2 at=rawHand.present?glm::vec2(rawHand.landmarks[9].x,rawHand.landmarks[9].y):glm::vec2(.5f);
            spawnSparkles(at,30,glm::vec3(1.0f,.95f,.6f));
            std::cout<<"[stage] game started\n";
        }
        if(stage==Stage::RichGameOver&&(snapped||keyEdge(GLFW_KEY_ENTER))) enterStage(Stage::TheRichLife,now);

        // ---- 2. Lamp on the marker; hand covering it starts the smoke -------
        if(stage==Stage::Lamp){
            const float t=secondsSince(stageStart);
            const float grow=std::clamp(t/LAMP_APPEAR_SECONDS,0.0f,1.0f);
            lampScale=1.0f-(1.0f-grow)*(1.0f-grow)*(1.0f-grow);   // ease-out pop-in
            const bool regionKnown=haveRubRegion&&regionAge<5.0f;
            coverFraction=(handUsable&&regionKnown)
                ?markerCoverFraction(h[0].landmarks,smoothedMarkerCorners,aspect):0.0f;
            const bool covering=t>=COVER_ARM_SECONDS&&coverFraction>=COVER_MIN_FRACTION;
            if(!covering) coverSince={};
            else if(coverSince.time_since_epoch().count()==0) coverSince=now;
            if((covering&&secondsSince(coverSince)>=COVER_HOLD_SECONDS)||keyEdge(GLFW_KEY_C))
                enterStage(Stage::Smoke,now);
        }

        // ---- 3. Smoke from the spout fills the screen while audio 1 plays ---
        if(stage==Stage::Smoke){
            const float smokeTime=secondsSince(stageStart);
            if(smokeTime>=SMOKE_COVER_SECONDS&&!smokeAudioStarted){
                audio.play(SoundCue::Narration1); smokeAudioStarted=true;
            }
            if(smokeTime>=smokeFadeStart+SMOKE_FADE_SECONDS) enterStage(Stage::Choices,now);
        }

        // ---- 4. Two wishes; resting the hand on one chooses it --------------
        if(stage==Stage::Choices){
            int under=-1;
            if(handUsable){
                const glm::vec2 palm(h[0].x,h[0].y), tipPoint(h[0].indexTipX,h[0].indexTipY);
                for(int i=0;i<2;++i)
                    if(insideWishBox(WISH_BOXES[i],tipPoint)||insideWishBox(WISH_BOXES[i],palm)){ under=i; break; }
            }
            for(int i=0;i<2;++i) if(under!=i) wishArmed[i]=true;
            if(secondsSince(stageStart)<.6f) under=-1;   // let the boxes fade in first
            if(under>=0&&!wishArmed[under]) under=-1;
            if(under!=wishHover){ wishHover=under; wishHoverSince=now; }
            int picked=-1;
            if(wishHover>=0&&secondsSince(wishHoverSince)>=WISH_DWELL_SECONDS) picked=wishHover;
            if(keyEdge(GLFW_KEY_1)) picked=0;
            if(keyEdge(GLFW_KEY_2)) picked=1;
            if(picked>=0){
                std::cout<<"Wish chosen: "<<(picked==0?"cool":"rich")<<"\n";
                enterStage(WISH_BOXES[picked].mission==MissionId::TheCoolLife?Stage::TheCoolLife:Stage::TheRichLife,now);
            }
        }

        // The sole hand is slot zero. Its index tip is the interaction point;
        // palm width only enlarges collision tolerance in the money mission.
        const bool validInteractionHand=h[0].present&&h[0].confidence>=0.55f;
        const glm::vec2 tip(h[0].indexTipX,h[0].indexTipY);
        if(validInteractionHand){
            handSpeed=havePreviousInteractionPoint
                ?glm::length(glm::vec2((tip.x-previousInteractionPoint.x)*float(fbW)/std::max(fbH,1),
                                       tip.y-previousInteractionPoint.y))/std::max(dt,.001f):0.0f;
            previousInteractionPoint=tip; havePreviousInteractionPoint=true;
        }else{
            handSpeed=0.0f; havePreviousInteractionPoint=false;
        }
        if(inWishScene) updateSparkles(dt);
        if(validInteractionHand){ lastHandLandmarks=h[0].landmarks; lastHandSeenAt=now; }
        if(stage==Stage::TheRichLife&&sceneGameStarted){
            std::vector<glm::vec2> handPoints;
            if(validInteractionHand){
                for(const auto& l:h[0].landmarks) handPoints.emplace_back(l.x,l.y);
                handPoints.emplace_back(h[0].x,h[0].y);   // palm centre
            }
            for(RichEvent e:updateRichGame(dt,now,handPoints,float(fbW)/float(std::max(fbH,1))))
                if(e==RichEvent::Caught) collisionTouched=true;
            if(richHearts<=0) enterStage(Stage::RichGameOver,now);
            else if(richScore>=RICH_GOAL) enterStage(Stage::MissionComplete,now);
        }else if(stage==Stage::RichGameOver){
            updateRichGame(dt,now,{},float(fbW)/float(std::max(fbH,1)));   // let the last notes fall away
        }else if(stage==Stage::TheCoolLife&&sceneGameStarted){
            int extended=0;
            if(validInteractionHand){
                constexpr int tips[]={8,12,16,20};
                constexpr int pips[]={6,10,14,18};
                const glm::vec2 wrist(h[0].landmarks[0].x*float(fbW)/std::max(fbH,1),
                                      h[0].landmarks[0].y);
                for(int f=0;f<4;++f){
                    const glm::vec2 tipPoint(h[0].landmarks[tips[f]].x*float(fbW)/std::max(fbH,1),
                                             h[0].landmarks[tips[f]].y);
                    const glm::vec2 pipPoint(h[0].landmarks[pips[f]].x*float(fbW)/std::max(fbH,1),
                                             h[0].landmarks[pips[f]].y);
                    if(glm::length(tipPoint-wrist)>glm::length(pipPoint-wrist)+.035f) ++extended;
                }
            }
            debugGesture=validInteractionHand?std::to_string(extended)+" FINGERS":"NO HAND";
            const int expected=std::min(danceStep+1,3);
            if(validInteractionHand&&extended==expected){
                if(stableFingerCount!=extended){stableFingerCount=extended; stableGestureSince=now;}
                if(std::chrono::duration<float>(now-stableGestureSince).count()>=.58f){
                    ++danceStep; stableFingerCount=0; stableGestureSince={};
                    gestureFeedbackUntil=now+std::chrono::milliseconds(650);
                    if(danceStep>=3){stage=Stage::MissionComplete; stageStart=now;}
                }
            }else{stableFingerCount=0; stableGestureSince={};}
        }
        if(stage==Stage::MissionComplete && keyEdge(GLFW_KEY_ENTER)) enterStage(Stage::WaitSnap,now);

        // ---- Lamp transform, bounds and shadow pass -------------------------
        const bool lampVisible=stage==Stage::Lamp||
            (stage==Stage::Smoke&&secondsSince(stageStart)<SMOKE_LAMP_HIDE_SECONDS);
        glm::mat4 model(1.0f), lightVP(1.0f);
        glm::vec3 lampCenter(0.0f); float lampRadius=0.5f, shadowWorldTexel=0.002f;
        if(lampVisible){
            if(turntableOn) turntableAngle+=dt*0.6f;
            model=buildLampModel();

            lampCenter=glm::vec3(model*glm::vec4(modelCenter,1.0f));
            const float s=markerAnchored?modelScale*(.12f/1.15f)*lampScale:modelScale*.80f*lampScale;
            lampRadius=0.5f*glm::length(modelHi-modelLo)*s;
            if(markerAnchored){
                floorY=lampPos.y; // the marker plane is the real-world ground plane
                floorInit=true;
            }else{
                float minY=1e9f;
                for(int c=0;c<8;++c){
                    const glm::vec3 corner((c&1)?modelHi.x:modelLo.x,
                        (c&2)?modelHi.y:modelLo.y,(c&4)?modelHi.z:modelLo.z);
                    minY=std::min(minY,(model*glm::vec4(corner,1.0f)).y);
                }
                if(!floorInit){ floorY=minY; floorInit=true; }
                floorY+=((minY-0.004f)-floorY)*std::min(1.0f,dt*10.0f);
            }

            // Keep the shadow camera and clipping distances proportional to the
            // object so the small real-world lamp retains useful shadow depth.
            const float ext=std::max(lampRadius*3.2f,0.01f);
            const float lightDistance=std::max(lampRadius*6.0f,0.06f);
            const float nearPlane=std::max(lampRadius*0.1f,0.001f);
            const float farPlane=std::max(lampRadius*12.0f,nearPlane+0.02f);
            const glm::mat4 lightView=glm::lookAt(
                lampCenter+KEY_DIR*lightDistance,lampCenter,glm::vec3(0,1,0));
            lightVP=glm::ortho(-ext,ext,-ext,ext,nearPlane,farPlane)*lightView;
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

        // Camera background (the wish worlds replace it with 3D scenes).
        if(cameraReady&&!inWishScene){
            glDisable(GL_DEPTH_TEST); glUseProgram(bgProgram);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,bgTexture);
            glUniform1i(glGetUniformLocation(bgProgram,"frameTex"),0);
            glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
            glEnable(GL_DEPTH_TEST);
        }

        if(inWishScene){
            const bool rich=chosenMission==MissionId::TheRichLife;
            const float sceneTime=secondsSince(sceneStart);
            const float aspectNow=float(fbW)/float(std::max(fbH,1));
            const float pxAspect=fbW>0?float(fbH)/float(fbW):.5625f;
            const glm::vec3 handGlow=rich?glm::vec3(.35f,.85f,1.0f):glm::vec3(.85f,.45f,1.0f);
            drawWishWorld(chosenMission,sceneTime,sceneTime,fbW,fbH);
            if(rich) drawBills(aspectNow);
            // The hand: a glowing hand built from the landmarks (always there
            // while tracked, fading briefly when lost) and, on top, the real
            // hand cut out of the camera when its mask is recent.
            if(lastHandSeenAt.time_since_epoch().count()!=0){
                const float lost=secondsSince(lastHandSeenAt);
                drawGlowHand(lastHandLandmarks,aspectNow,sceneTime,std::clamp(1.0f-(lost-.15f)/.4f,0.0f,1.0f),handGlow);
            }
            if(cameraReady&&handMaskReady){
                const float age=secondsSince(occlusionReceived);
                if(age<.7f) drawHandCutout(maskW,maskH,handGlow,std::clamp(1.0f-(age-.25f)/.45f,0.0f,1.0f));
            }
            drawSparkles(pxAspect);
            if(rich){
                if(lastMissAt.time_since_epoch().count()!=0){
                    const float t=secondsSince(lastMissAt);
                    if(t<.6f) drawVignette(glm::vec4(.9f,.05f,.05f,.75f*(1.0f-t/.6f)));
                }
                if(lastCatchAt.time_since_epoch().count()!=0){
                    const float t=secondsSince(lastCatchAt);
                    if(t<.35f) drawVignette(glm::vec4(1.0f,.8f,.2f,.35f*(1.0f-t/.35f)));
                }
                drawRichHud(now,pxAspect);
            }else if(stage==Stage::TheCoolLife&&sceneGameStarted){
                drawCoolHud();
                if(now<gestureFeedbackUntil){
                    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
                    rect(-.34f,-.02f,.68f,.14f,glm::vec4(.38f,.10f,.8f,.72f));
                    drawCenteredText("NICE MOVE!",0.0f,.08f,.012f,glm::vec4(1,1,1,1));
                    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
                }
            }
            if(stage==Stage::TheRichLife||stage==Stage::TheCoolLife){
                drawSceneIntro(sceneTime,aspectNow,rich?glm::vec3(.45f,.85f,1.0f):glm::vec3(.85f,.45f,1.0f));
                drawSceneTitle(chosenMission,sceneTime);
                if(!sceneGameStarted&&sceneTime>=SCENE_INTRO_SECONDS) drawPrompt("SNAP TO START",sceneTime);
                if(sceneGameStarted&&secondsSince(sceneGoAt)<SCENE_GO_SECONDS){
                    const float t=secondsSince(sceneGoAt);
                    const float sc=.035f*(1.0f+.6f*std::exp(-t*6.0f));
                    glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
                    drawCenteredText("GO!",0.0f,.12f+sc*3.5f,sc,glm::vec4(1.0f,.95f,.5f,std::clamp(1.0f-(t-.5f)/.4f,0.0f,1.0f)));
                    glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
                }
            }
            if(stage==Stage::RichGameOver){
                glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
                rect(-.72f,-.26f,1.44f,.56f,glm::vec4(.03f,.0f,.01f,.85f));
                drawCenteredText("OUT OF HEARTS",0.0f,.18f,.018f,glm::vec4(1.0f,.35f,.4f,1));
                drawCenteredText("YOU CAUGHT "+std::to_string(richPounds)+" EGP",0.0f,.0f,.011f,glm::vec4(1.0f,.9f,.5f,1));
                drawCenteredText("SNAP TO TRY AGAIN",0.0f,-.14f,.009f,glm::vec4(1,1,1,1));
                glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
            }
        }
        if(stage==Stage::MissionComplete){
            glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
            rect(-.70f,-.22f,1.40f,.44f,glm::vec4(.015f,.01f,.03f,.88f));
            drawCenteredText("MISSION COMPLETE",0.0f,.08f,.016f,glm::vec4(1.0f,.9f,.48f,1));
            drawCenteredText("PRESS ENTER TO PLAY AGAIN",0.0f,-.08f,.008f,glm::vec4(1,1,1,1));
            glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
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
            glUniform3fv(modelProgram("cameraPos"),1,glm::value_ptr(cameraPosition));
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

        const bool occlusionFresh=handMaskReady &&
            std::chrono::duration<float>(now-occlusionReceived).count()<0.25f;
        const int64_t netNow=networkNowMs();
        const auto recent=[&](const std::atomic<int64_t>& stamp,int64_t ageMs){
            const int64_t seen=stamp.load(); return seen>0 && netNow-seen<ageMs;
        };
        const bool cameraConnected=recent(lastCameraDataMs,1500);
        const bool handsConnected=recent(lastHandDataMs,1500);
        const bool maskConnected=recent(lastOcclusionDataMs,2000);
        if(lampVisible && cameraReady && occlusionFresh && fbW>0 && fbH>0){
            if(!handOcclusionDepthFbo) glGenFramebuffers(1,&handOcclusionDepthFbo);
            if(handDepthW!=static_cast<GLuint>(fbW) || handDepthH!=static_cast<GLuint>(fbH)){
                glBindTexture(GL_TEXTURE_2D,virtualDepthTexture);
                glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT32F,fbW,fbH,0,
                             GL_DEPTH_COMPONENT,GL_FLOAT,nullptr);
                glBindFramebuffer(GL_FRAMEBUFFER,handOcclusionDepthFbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,
                                       GL_TEXTURE_2D,virtualDepthTexture,0);
                glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
                if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
                    std::cerr<<"Hand occlusion depth framebuffer incomplete\n";
                glBindFramebuffer(GL_FRAMEBUFFER,0);
                handDepthW=static_cast<GLuint>(fbW); handDepthH=static_cast<GLuint>(fbH);
            }
            // Render a single-sample camera-space depth map for the lamp. This
            // avoids relying on implementation-specific multisample depth resolves.
            glBindFramebuffer(GL_FRAMEBUFFER,handOcclusionDepthFbo);
            glViewport(0,0,fbW,fbH); glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
            glClearDepth(1.0); glClear(GL_DEPTH_BUFFER_BIT);
            glUseProgram(occlusionDepthProgram);
            glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"model"),1,
                               GL_FALSE,glm::value_ptr(model));
            glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"view"),1,
                               GL_FALSE,glm::value_ptr(view));
            glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"projection"),1,
                               GL_FALSE,glm::value_ptr(projection));
            for(const Mesh& mesh:meshes){
                if(mesh.alphaMode==2) continue;
                glBindVertexArray(mesh.vao); glDrawArrays(GL_TRIANGLES,0,mesh.count);
            }
            glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,fbW,fbH);
            glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_BLEND);
            glUseProgram(handOcclusionProgram);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,bgTexture);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,handMaskTexture);
            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D,virtualDepthTexture);
            glUniform1i(glGetUniformLocation(handOcclusionProgram,"cameraTex"),0);
            glUniform1i(glGetUniformLocation(handOcclusionProgram,"handMaskTex"),1);
            glUniform1i(glGetUniformLocation(handOcclusionProgram,"virtualDepthTex"),2);
            glUniform1f(glGetUniformLocation(handOcclusionProgram,"handDepth0"),occlusionDepth0);
            glUniform1f(glGetUniformLocation(handOcclusionProgram,"handDepth1"),occlusionDepth1);
            glUniform1f(glGetUniformLocation(handOcclusionProgram,"nearPlane"),markerAnchored?0.01f:0.05f);
            glUniform1f(glGetUniformLocation(handOcclusionProgram,"farPlane"),markerAnchored?10.0f:50.0f);
            glUniform1i(glGetUniformLocation(handOcclusionProgram,"debugMask"),showHandMaskDebug?1:0);
            glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
            glDepthMask(GL_TRUE); glEnable(GL_DEPTH_TEST); glActiveTexture(GL_TEXTURE0);
        }

        if(stage==Stage::Smoke){
            glDisable(GL_DEPTH_TEST);
            drawSmoke(secondsSince(stageStart),smokeOriginNdc,fbW>0?float(fbH)/float(fbW):.5625f,smokeFadeStart);
            glEnable(GL_DEPTH_TEST);
        }

        drawNetworkStatus(cameraConnected,handsConnected,maskConnected);

        if(stage==Stage::WaitSnap) drawPrompt("SNAP YOUR FINGERS",secondsSince(stageStart));
        if(stage==Stage::Lamp&&secondsSince(stageStart)>=COVER_ARM_SECONDS){
            if(!haveFilteredPose) drawPrompt("SHOW THE MARKER TO THE CAMERA",secondsSince(stageStart));
            else drawPrompt("COVER THE LAMP WITH YOUR HAND",secondsSince(stageStart));
        }
        if(stage==Stage::Choices){
            glDisable(GL_DEPTH_TEST);
            drawChoices(secondsSince(stageStart)/.6f,wishHover,
                        wishHover>=0?secondsSince(wishHoverSince)/WISH_DWELL_SECONDS:0.0f);
            glEnable(GL_DEPTH_TEST);
        }
        const float pixelAspect=fbW>0?float(fbH)/float(fbW):0.5625f;
        if(handDebugMode||stage==Stage::Choices)
            drawHandCursor(0,handCursors[0],now,handDebugMode,pixelAspect);
        if(handDebugMode){
            glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
            if(markerRegionActive) for(const auto& corner:smoothedMarkerCorners){
                const float x=corner.x*2.0f-1.0f,y=1.0f-corner.y*2.0f;
                rect(x-.009f,y-.009f,.018f,.018f,glm::vec4(.15f,.9f,.65f,.9f));
            }
            for(int i=0;i<2;++i) if(h[i].present){
                const glm::vec2 tip(h[i].indexTipX,h[i].indexTipY);
                const bool onMarker=markerRegionActive&&pointInMarkerQuad(tip,smoothedMarkerCorners);
                for(const auto& landmark:h[i].landmarks){
                    const float lx=landmark.x*2.0f-1.0f,ly=1.0f-landmark.y*2.0f;
                    rect(lx-.0035f*pixelAspect,ly-.0035f,.007f*pixelAspect,.007f,
                         glm::vec4(.25f,.92f,.56f,.9f));
                }
                const float x=tip.x*2.0f-1.0f,y=1.0f-tip.y*2.0f;
                rect(x-.012f*pixelAspect,y-.012f,.024f*pixelAspect,.024f,
                     onMarker?glm::vec4(1.0f,.78f,.12f,1.0f):glm::vec4(.1f,.85f,1.0f,.9f));
                rect(x-.006f*pixelAspect,y-.006f,.012f*pixelAspect,.012f,
                     glm::vec4(.05f,.04f,.02f,1.0f));
            }
            glDisable(GL_BLEND); glEnable(GL_DEPTH_TEST);
        }

        std::string title="The Wish Gone Wrong | ";
        if(stage==Stage::WaitSnap) title+="Snap your fingers (SPACE to test)";
        else if(stage==Stage::Lamp) title+="Cover the lamp on the marker with your hand (C to test)";
        else if(stage==Stage::Smoke) title+="A wish is materializing...";
        else if(stage==Stage::Choices) title+="Hold your hand on a wish (1 cool, 2 rich)";
        else if(stage==Stage::TheRichLife) title+="Rich wish | caught "+std::to_string(richScore)+" / "+std::to_string(RICH_GOAL)+
            " | hearts "+std::to_string(richHearts)+"";
        else if(stage==Stage::RichGameOver) title+="Out of hearts | snap (or ENTER) to try again";
        else if(stage==Stage::TheCoolLife) title+="Disco mission | next gesture "+std::to_string(std::min(danceStep+1,3));
        else title+="Mission complete | ENTER to play again";
        title+=" | ";
        if(!anchoringEnabled) title+="anchor OFF";
        else if(!haveFilteredPose) title+="waiting for marker (fixed fallback)";
        else if(markerVisible && arPose.source==2) title+="anchored via chessboard (marker hidden)";
        else if(markerVisible && arPose.source==3) title+="pose held briefly";
        else if(markerVisible) title+="anchored";
        else title+="marker lost, holding pose";
        if(occlusionFresh){
            title+=" | hand mask "+std::to_string(handMaskPixels)+"px "+
                std::to_string(occlusionDepth0).substr(0,4)+"/"+
                std::to_string(occlusionDepth1).substr(0,4)+"m";
        }else title+=" | waiting for hand mask";
        title+=" | PHONE VIDEO "+std::string(cameraConnected?"CONNECTED":"WAITING");
        title+=" | HAND DATA "+std::string(handsConnected?"CONNECTED":"WAITING");
        title+=" | OCCLUSION "+std::string(maskConnected?"CONNECTED":"WAITING");
        title+=handDebugMode?" | HAND DEBUG ON":" | D: hand debug";
        if(handDebugMode) title+=markerRegionActive?" | MARKER REGION READY":" | MARKER REGION LOST";
        if(handDebugMode){
            title+=" | CONF "+std::to_string(h[0].confidence).substr(0,4);
            title+=" | TIP "+std::to_string(h[0].indexTipX).substr(0,4)+","+
                std::to_string(h[0].indexTipY).substr(0,4);
            title+=" | GESTURE "+debugGesture;
            title+=" | HIT "+std::string(collisionTouched?"YES":"NO");
            title+=" | COVER "+std::to_string(int(coverFraction*100.0f))+"%";
            title+=" | MIC "+(snapListener.available?std::to_string(snapListener.level.load()).substr(0,5):std::string("OFF"));
        }
        title+=showHandMaskDebug?" | O mask debug ON":" | O mask debug OFF";
        title+=" | M anchor, R reset";
        glfwSetWindowTitle(window,title.c_str());
        if(screenshotPath&&secondsSince(appStart)>screenshotAfter){
            cv::Mat shot(fbH,fbW,CV_8UC3);
            glPixelStorei(GL_PACK_ALIGNMENT,1);
            glReadBuffer(GL_BACK);
            glReadPixels(0,0,fbW,fbH,GL_BGR,GL_UNSIGNED_BYTE,shot.data);
            cv::flip(shot,shot,0);
            cv::imwrite(screenshotPath,shot);
            std::cout<<"Saved screenshot "<<screenshotPath<<"\n";
            glfwSetWindowShouldClose(window,1);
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
    const int mfd=markerSocketFd.load();
    if(mfd>=0) shutdown(mfd,SHUT_RDWR);
    const int ofd=occlusionClientFd.load();
    if(ofd>=0) shutdown(ofd,SHUT_RDWR);
    const int olfd=occlusionListenFd.load();
    if(olfd>=0) shutdown(olfd,SHUT_RDWR);
    const int dfd=discoverySocketFd.load();
    if(dfd>=0) shutdown(dfd,SHUT_RDWR);
    if(cameraThread.joinable()) cameraThread.join();
    if(handThread.joinable()) handThread.join();
    if(markerThread.joinable()) markerThread.join();
    if(occlusionThread.joinable()) occlusionThread.join();
    if(discoveryThread.joinable()) discoveryThread.join();
    snapListener.stop();
    audio.stop();
    for(const Model* m:{&lampModel,&mallModel})
        for(const Mesh& mesh:m->meshes){ glDeleteVertexArrays(1,&mesh.vao); glDeleteBuffers(1,&mesh.vbo); }
    for(const auto& t:moneyTextures) glDeleteTextures(1,&t.id);
    glDeleteVertexArrays(1,&moneyVao); glDeleteBuffers(1,&moneyQuadVbo); glDeleteBuffers(1,&moneyInstanceVbo);
    for(GLuint program:{sceneBackdropProgram,sceneLightsProgram,handCutoutProgram,spriteProgram,vignetteProgram,moneyProgram,
                        glowHandProgram,sceneIntroProgram})
        glDeleteProgram(program);
    for(GLuint texture:ownedMaterialTextures) glDeleteTextures(1,&texture);
    glDeleteTextures(1,&ibl.env); glDeleteTextures(1,&ibl.irradiance);
    glDeleteTextures(1,&ibl.prefilter); glDeleteTextures(1,&ibl.brdf);
    glDeleteTextures(1,&shadowTex); glDeleteFramebuffers(1,&shadowFbo);
    glDeleteTextures(1,&bgTexture); glDeleteTextures(1,&handMaskTexture);
    glDeleteTextures(1,&virtualDepthTexture);
    if(handOcclusionDepthFbo) glDeleteFramebuffers(1,&handOcclusionDepthFbo);
    glDeleteVertexArrays(1,&bgVao); glDeleteBuffers(1,&bgVbo);
    glDeleteVertexArrays(1,&flatVao); glDeleteBuffers(1,&flatVbo);
    glDeleteVertexArrays(1,&smokeVao); glDeleteBuffers(1,&smokeQuadVbo); glDeleteBuffers(1,&smokeInstancesVbo);
    glDeleteVertexArrays(1,&emptyVao);
    glDeleteProgram(bgProgram); glDeleteProgram(handOcclusionProgram);
    glDeleteProgram(occlusionDepthProgram); glDeleteProgram(flatProgram);
    glDeleteProgram(smokeProgram);
    glDeleteProgram(modelProgram.id); glDeleteProgram(depthProgram.id); glDeleteProgram(floorProgram.id);
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
