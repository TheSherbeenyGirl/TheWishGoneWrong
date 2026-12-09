// The Wish Gone Wrong - AR lamp renderer and story
//
// Snap -> soft particle smoke reveals the lamp -> the lamp awakens (glow,
// tremble, golden pulse) -> three portals emerge -> rest a hand in a portal to
// enter a mini-game -> swipe up to return to the portals.
// Eight portals: two playable wishes, THE FINAL TREAT (unlocked after both),
// five COMING SOON. A short cinematic precedes every game; the
// final treat leads into the ending. All sound goes through AudioManager.
//
// Networking is unchanged: camera TCP 5006, H2PK hands UDP 5005 (two hands),
// ArUco pose UDP 5007, hand mask TCP 5008, discovery UDP 5010. Pinch, open
// palm and swipe are all classified here from the 21 landmarks per hand.
//
// Modules: gfx (shader helpers), ui (SDF text, panels, rings), particles,
// gestures (pinch/open/fist, swipe-up, dwell buttons), portals, rich_game
// ("RICH RICH"), spell_game ("The Final Treat").
//
// Keys (testing only): SPACE snap, 1/2/3 portal, ENTER start/again, H home,
// M marker anchoring, D hand debug, O mask debug, T turntable, L light
// estimation, S shadows, G ground shadow, UP/DOWN exposure.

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
#include <utility>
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

#include "audio.h"
#include "cutie_game.h"
#include "game_events.h"
#include "gfx.h"
#include "gestures.h"
#include "particles.h"
#include "portals.h"
#include "rich_game.h"
#include "spell_game.h"
#include "ui.h"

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
// Camera finger snap: thumb meets the middle finger, then flicks open within this window.
constexpr float GESTURE_SNAP_WINDOW_SECONDS = 0.35f;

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
out vec3 LocalPos;
out vec2 UV;
out mat3 TBN;
void main(){
    LocalPos = aPos;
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
in vec3 LocalPos;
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
// Story effects (0 = off, the default for every other model):
//   hideAmount  1 = fully dissolved, 0 = solid; the lamp materialises in the smoke
//   glowAmount  awakening: warm emissive glow, brighter gold and a Fresnel rim
uniform float hideAmount, glowAmount, effectTime, dissolveScale;
uniform vec3 glowColor;

const float PI = 3.14159265359;
float hash3(vec3 p){ return fract(sin(dot(p,vec3(127.1,311.7,74.7)))*43758.5453); }
float noise3(vec3 p){
    vec3 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(mix(hash3(i),hash3(i+vec3(1,0,0)),f.x),mix(hash3(i+vec3(0,1,0)),hash3(i+vec3(1,1,0)),f.x),f.y),
               mix(mix(hash3(i+vec3(0,0,1)),hash3(i+vec3(1,0,1)),f.x),mix(hash3(i+vec3(0,1,1)),hash3(i+vec3(1,1,1)),f.x),f.y),f.z);
}
float fbm3(vec3 p){ float v=0.0,a=0.5; for(int i=0;i<4;++i){ v+=a*noise3(p); p=p*2.03+vec3(1.7,9.2,3.1); a*=0.5; } return v; }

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
    float dissolveEdge = 0.0;
    if(hideAmount > 0.0){
        float n = fbm3(LocalPos*dissolveScale + vec3(0.0, effectTime*0.35, 0.0));
        float threshold = hideAmount*1.12 - 0.06;
        if(n < threshold) discard;
        dissolveEdge = 1.0 - smoothstep(0.0, 0.07, n - threshold);
    }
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

    if(glowAmount > 0.0){
        float fres = pow(1.0 - NdotV, 3.0);
        float shimmer = 0.85 + 0.15*sin(effectTime*5.0 + FragPos.y*40.0);
        color *= 1.0 + glowAmount*0.45;                                   // the gold brightens
        color += glowColor * glowAmount * (0.22*albedo*2.0 + 1.3*fres) * shimmer;
    }
    color += glowColor * dissolveEdge * 5.0;                              // glowing edge of the reveal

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
using gfx::makeProgram;
using gfx::Prog;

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
GLuint bgProgram=0,bgTexture=0,bgVao=0,bgVbo=0;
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

// Sound: see audio.h / audio.cpp (AudioManager). Files live in assets/audio/.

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

// ============================================================ wish scenes ===
// Inside the rich wish the camera feed is replaced by a world drawn in
// fragment shaders plus your mall model (assets/models/mall.glb). Only the
// player's hand is cut out of the camera image and drawn into it.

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
// Swipe-up transition: a veil that rises from the bottom, filled with
// upward light streaks. It covers the band lo..hi (measured from the bottom).
const char* transitionFS = R"(
#version 460 core
in vec2 Tex; out vec4 Frag;
uniform float lo, hi, time, aspect; uniform vec3 tint;
float hash(float n){ return fract(sin(n)*43758.5453); }
void main(){
    float u=1.0-Tex.y;                                   // 0 bottom .. 1 top
    float inside=smoothstep(lo-0.04,lo+0.04,u)*(1.0-smoothstep(hi-0.04,hi+0.04,u));
    vec3 c=mix(vec3(0.02,0.02,0.06),mix(vec3(0.05,0.04,0.12),tint*0.22,0.6),u);
    // Thin soft rays of light streaming upward.
    float x=Tex.x*aspect*70.0, cell=floor(x), fx=fract(x)-0.5, h=hash(cell);
    float ray=exp(-fx*fx*90.0)*step(0.62,h);
    float along=fract(u*0.7-time*(0.9+1.6*h)+h*13.0);
    float trail=pow(along,7.0)*smoothstep(1.0,0.97,along);
    c+=tint*ray*trail*(0.6+0.8*h);
    // Bright leading edge where the veil meets the scene.
    float edge=exp(-abs(u-hi)*30.0)*step(hi,1.04)+exp(-abs(u-lo)*30.0)*step(0.001,lo);
    Frag=vec4(c*inside+tint*edge*0.9,inside);
}
)";

GLuint sceneBackdropProgram=0, sceneLightsProgram=0, handCutoutProgram=0, glowHandProgram=0,
       sceneIntroProgram=0, transitionProgram=0;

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

void initScenes(){
    sceneBackdropProgram=makeProgram(backgroundVS,sceneBackdropFS);
    sceneLightsProgram=makeProgram(backgroundVS,sceneLightsFS);
    handCutoutProgram=makeProgram(backgroundVS,handCutoutFS);
    glowHandProgram=makeProgram(backgroundVS,glowHandFS);
    sceneIntroProgram=makeProgram(backgroundVS,sceneIntroFS);
    transitionProgram=makeProgram(backgroundVS,transitionFS);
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
void drawWishWorld(float time,float introTime,int fbW,int fbH){
    constexpr bool disco=false;   // the backdrop shader also has a disco mode (0)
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
void drawTransitionVeil(float lo,float hi,float time,float aspect,glm::vec3 tint){
    glDisable(GL_DEPTH_TEST); gfx::blendPremultiplied();
    glUseProgram(transitionProgram);
    glUniform1f(glGetUniformLocation(transitionProgram,"lo"),lo);
    glUniform1f(glGetUniformLocation(transitionProgram,"hi"),hi);
    glUniform1f(glGetUniformLocation(transitionProgram,"time"),time);
    glUniform1f(glGetUniformLocation(transitionProgram,"aspect"),aspect);
    glUniform3fv(glGetUniformLocation(transitionProgram,"tint"),1,glm::value_ptr(tint));
    glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
    glDisable(GL_BLEND);
}

// ============================================================== story ===
// WaitSnap -> Summon (smoke reveals the lamp, then clears) -> WaitTouch (the
// lamp sits dark until a hand touches it; holding the touch charges it) -> Awaken (glow,
// shake, golden pulse) -> Portals (eight portals; rest a hand in a playable one) ->
// Cinematic (wish intro) -> EnterGame (the portal swallows the view) ->
// RichRich / CutiePatpoti / FinalTreat. Completing THE FINAL TREAT -> Ending.
// Swiping up in a game -> GoHome (rising veil) -> Portals.
enum class Stage { WaitSnap, Summon, WaitTouch, Awaken, Portals, Cinematic, EnterGame, RichRich, CutiePatpoti, FinalTreat,
                   Ending, GoHome };
const char* stageName(Stage s){
    switch(s){
        case Stage::WaitSnap: return "wait for snap";
        case Stage::Summon: return "summon (smoke reveals the lamp)";
        case Stage::WaitTouch: return "touch the lamp";
        case Stage::Awaken: return "lamp awakening";
        case Stage::Portals: return "portals";
        case Stage::Cinematic: return "cinematic intro";
        case Stage::EnterGame: return "entering portal";
        case Stage::RichRich: return "RICH RICH";
        case Stage::CutiePatpoti: return "CUTIE PATPOTI";
        case Stage::FinalTreat: return "THE FINAL TREAT";
        case Stage::Ending: return "final cinematic";
        case Stage::GoHome: return "returning home";
    }
    return "?";
}
constexpr float SUMMON_EMIT_SECONDS=2.3f;
constexpr float SUMMON_REVEAL_START=0.8f, SUMMON_REVEAL_END=2.8f;
constexpr float SUMMON_MIN_SECONDS=3.6f, SUMMON_MAX_SECONDS=6.5f;
constexpr float TOUCH_CHARGE_SECONDS=0.7f;   // hand on the lamp this long wakes it
constexpr float AWAKEN_SECONDS=3.4f, AWAKEN_PULSE_AT=2.1f;
constexpr float GO_HOME_COVER_SECONDS=0.45f, GO_HOME_REVEAL_SECONDS=0.6f;
constexpr float SCENE_INTRO_SECONDS=1.8f;
// Cinematic before a game (title, caption and instruction).
constexpr float CINEMATIC_SECONDS=4.2f;
constexpr float FINALE_DELAY_SECONDS=2.8f;   // THE FINAL TREAT complete -> ending
// The buttons wait a little so the stamp, the confetti and the start of the
// ending song can be enjoyed; the song itself keeps playing after leaving.
constexpr float ENDING_STAMP_AT=2.2f, ENDING_BUTTONS_AT=9.0f;
constexpr float FALLBACK_PORTAL_LAMP_Y=-0.66f, FALLBACK_PORTAL_LAMP_SCALE=0.62f;
const glm::vec3 LAMP_GLOW_COLOR(1.0f,0.68f,0.26f);

float secondsSince(std::chrono::steady_clock::time_point t){
    return std::chrono::duration<float>(std::chrono::steady_clock::now()-t).count();
}
float smooth01(float e0,float e1,float x){
    const float t=std::clamp((x-e0)/(e1-e0),0.0f,1.0f); return t*t*(3.0f-2.0f*t);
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
Hand handFromLandmarks(const Landmarks& lm,float confidence){
    Hand out; out.present=true; out.confidence=confidence; out.landmarks=lm;
    out.indexTipX=std::clamp(lm[8].x,0.0f,1.0f); out.indexTipY=std::clamp(lm[8].y,0.0f,1.0f);
    out.x=(lm[0].x+lm[5].x+lm[9].x+lm[13].x+lm[17].x)/5.0f;
    out.y=(lm[0].y+lm[5].y+lm[9].y+lm[13].y+lm[17].y)/5.0f;
    return out;
}

// ---- Autoplay (TWGW_AUTOPLAY=1) -----------------------------------------
// Plays the whole experience with synthetic hands so every stage, gesture
// and transition can be exercised without the phone. The synthetic 21-point
// hands go through the same filters and gesture classifier as real ones.
struct AutoplayBot {
    bool enabled=false, finished=false;
    glm::vec2 center{0.5f,0.95f}, goal{0.5f,0.95f};
    float speed=0.9f;
    HandPose poseA=HandPose::Open, poseB=HandPose::Open; float blend=1.0f;
    bool present=false;
    Stage lastStage=Stage::WaitSnap; float stageTime=0.0f;
    int portalVisits=0, treatStep=0, swipeStep=0, targetRune=-1;
    float stepTime=0.0f;
    bool wrongRuneDone=false, wrongMoneyDone=false, pushDone=false;
    int richStep=0; float pushStartY=0.0f;
    // 0 touch a COMING SOON portal, 1 touch the locked one, 2 hover RICH RICH and
    // leave before its clip ends (must cancel), 3 rest away from it, 4 play.
    int pokeStep=0; float pokeTime=0.0f;
    bool pressEnter=false;   // ENTER stand-in: skip a portal clip
    glm::vec2 palmOffset{0.0f}, pinchOffset{0.0f}, indexOffset{0.0f};
    static constexpr float HAND_SIZE=0.11f;

    void setPose(HandPose p){ if(p!=poseB){ poseA=poseB; poseB=p; blend=0.0f; } }
    void calibrate(float aspect){
        auto mean=[](const Landmarks& l){ return (glm::vec2(l[0])+glm::vec2(l[5])+glm::vec2(l[9])+glm::vec2(l[13])+glm::vec2(l[17]))/5.0f; };
        const Landmarks open=makeSyntheticHand({0.5f,0.5f},HAND_SIZE,aspect,HandPose::Open);
        const Landmarks pinch=makeSyntheticHand({0.5f,0.5f},HAND_SIZE,aspect,HandPose::Pinch);
        palmOffset=mean(open)-glm::vec2(0.5f);
        pinchOffset=(glm::vec2(pinch[4])+glm::vec2(pinch[8]))*0.5f-glm::vec2(0.5f);
        indexOffset=glm::vec2(open[8])-glm::vec2(0.5f);
    }
    bool arrived() const { return glm::length(goal-center)<0.004f; }
    bool swipe(float dt){   // returns true when the swipe motion has finished
        stepTime+=dt;
        setPose(HandPose::Open);
        if(swipeStep==0){ goal=glm::vec2(0.84f,0.84f)-palmOffset; speed=0.9f; if(arrived()&&stepTime>1.2f){ swipeStep=1; stepTime=0.0f; } }
        else if(swipeStep==1){ goal=glm::vec2(0.84f,0.08f)-palmOffset; speed=2.4f; if(arrived()){ swipeStep=2; stepTime=0.0f; } }
        else { speed=0.9f; return true; }
        return false;
    }
    void update(float dt,Stage stage,float aspect,glm::vec2 lampTarget,const PortalManager& portals,
                const RichRichGame& rich,const CutiePatpotiGame& cutie,const FinalTreatGame& treat,
                const DwellButton& endButton,Hand out[2]){
        if(stage!=lastStage){
            if(stage==Stage::EnterGame) ++portalVisits;
            lastStage=stage; stageTime=0.0f; swipeStep=0; stepTime=0.0f; treatStep=0; targetRune=-1; speed=0.9f;
        }
        stageTime+=dt;
        present=true;
        Hand second;   // an idle second hand, to exercise two-hand tracking
        switch(stage){
            case Stage::WaitSnap:
                present=stageTime>0.6f;
                center=goal=glm::vec2(0.55f,0.58f);
                setPose(stageTime>1.4f&&stageTime<1.58f?HandPose::SnapPinch:HandPose::Open);
                if(stageTime>5.0f) stageTime=1.0f;
                second=handFromLandmarks(makeSyntheticHand({0.86f,0.80f},HAND_SIZE,aspect,HandPose::Fist),0.9f);
                break;
            case Stage::Summon: case Stage::Awaken:
                present=false; center=goal=glm::vec2(0.5f,0.95f); break;
            case Stage::WaitTouch:   // wait a moment, then reach out and touch the lamp
                setPose(HandPose::Open); speed=0.6f;
                goal=stageTime>1.5f?lampTarget-palmOffset:glm::vec2(0.80f,0.95f);
                break;
            case Stage::Portals: case Stage::Cinematic: case Stage::EnterGame: {
                setPose(HandPose::Open);
                if(stage==Stage::Portals&&portals.ready()&&portals.selected()<0&&!portals.unlocking()){
                    int target=-1;
                    if(pokeStep==0) target=int(PortalId::SoWhat);          // a COMING SOON portal must not open
                    else if(pokeStep==1) target=int(PortalId::FinalTreat); // nor the locked one
                    else if(pokeStep==2) target=int(PortalId::RichRich);   // hover, then leave early
                    else if(pokeStep==3) target=-1;
                    else if(!portals.portal(0).completed) target=0;
                    else if(!portals.portal(1).completed) target=1;
                    else if(!portals.portal(2).completed&&portals.portal(2).playable()) target=2;
                    if(target>=0){ speed=0.8f; goal=portals.portal(target).pos-palmOffset; }
                    else goal=glm::vec2(0.5f,0.92f);
                    if(pokeStep<2&&portals.portal(target).touchTime>1.6f){
                        std::cout<<"[autoplay] "<<portals.portal(target).title<<" was touched and did NOT open (ok)\n";
                        ++pokeStep;
                    }
                    if(pokeStep==2&&portals.portal(target).hovered&&(pokeTime+=dt)>2.5f){
                        std::cout<<"[autoplay] leaving RICH RICH before its clip ends (must cancel)\n";
                        ++pokeStep; pokeTime=0.0f;
                    }
                    if(pokeStep==3&&(pokeTime+=dt)>1.2f){
                        std::cout<<"[autoplay] RICH RICH "<<(portals.selected()<0?"did NOT open (ok)":"OPENED (wrong)")<<"\n";
                        ++pokeStep; pokeTime=0.0f;
                    }
                    // The first wish waits for its clip to finish; later ones press ENTER to skip it.
                    if(pokeStep>=4&&target>=0&&portalVisits>0&&portals.portal(target).hovered&&(pokeTime+=dt)>2.0f){
                        pressEnter=true; pokeTime=0.0f;
                        std::cout<<"[autoplay] ENTER on "<<portals.portal(target).title<<"\n";
                    }
                    if(target<0&&portals.portal(2).completed&&!finished){
                        finished=true; std::cout<<"[autoplay] all three wishes completed and back at the portals; run complete\n";
                    }
                }else if(stage==Stage::Portals) goal=glm::vec2(0.5f,0.92f);
                second=handFromLandmarks(makeSyntheticHand({0.90f,0.88f},HAND_SIZE,aspect,HandPose::Fist),0.9f);
                break;
            }
            case Stage::CutiePatpoti: {
                setPose(HandPose::Open);
                if(cutie.phase()==CutiePatpotiGame::Phase::Intro){ goal=cutie.button().center-palmOffset; break; }
                if(cutie.phase()==CutiePatpotiGame::Phase::Complete){
                    if(cutie.phaseTime()>2.0f) swipe(dt); else goal=glm::vec2(0.84f,0.92f);
                    break;
                }
                speed=1.1f;
                const glm::vec2 tip=center+indexOffset;
                const CutiePatpotiGame::Heart* best=nullptr; float bestD=1e9f;
                for(const auto& h:cutie.hearts()){
                    if(!h.active||h.pop>=0.0f||h.kind==CutiePatpotiGame::HeartKind::Broken||h.pos.y>0.9f||h.pos.y<0.14f) continue;
                    const float d=aspectDistance(tip,h.pos,aspect);
                    if(d<bestD){ bestD=d; best=&h; }
                }
                if(best) goal=best->pos+best->vel*0.12f-indexOffset;
                break;
            }
            case Stage::Ending:
                setPose(HandPose::Open); speed=0.7f;
                goal=stageTime>ENDING_BUTTONS_AT+0.4f?endButton.center-palmOffset:glm::vec2(0.20f,0.97f);
                break;
            case Stage::RichRich: {
                if(rich.phase()!=RichRichGame::Phase::Playing){
                    if(rich.phase()==RichRichGame::Phase::Complete&&stageTime>2.0f){ swipe(dt); break; }
                    goal=rich.phase()==RichRichGame::Phase::Intro?rich.button().center-palmOffset:glm::vec2(0.84f,0.92f);
                    setPose(HandPose::Open); break;
                }
                const RichRichGame::Item* live=nullptr;
                for(const auto& it:rich.items())
                    if(it.active&&it.state==RichRichGame::ItemState::Live) live=&it;
                if(!live){ setPose(HandPose::Pinch); goal=glm::vec2(0.5f,0.30f)-palmOffset; richStep=0; break; }   // pinch: no force
                if(live->shake>0.5f&&!wrongMoneyDone){ wrongMoneyDone=true; std::cout<<"[autoplay] wrong target bounced the money back\n"; }
                const glm::vec2 palm=center+palmOffset;
                stepTime+=dt;
                if(!pushDone){
                    // Once: open hand just below the money pushes it upward.
                    if(richStep==0){ setPose(HandPose::Pinch); speed=0.9f; goal=live->pos+glm::vec2(0.0f,0.16f)-palmOffset;
                                     if(arrived()){ richStep=1; stepTime=0.0f; pushStartY=live->pos.y; setPose(HandPose::Open); } }
                    else if(stepTime>0.8f){ pushDone=true; richStep=0;
                        std::cout<<"[autoplay] open hand pushed the money "<<(pushStartY-live->pos.y>0.03f?"away (ok)":"NOT AWAY")
                                 <<", moved "<<(pushStartY-live->pos.y)<<"\n"; }
                    break;
                }
                int t=live->coin?0:1;
                if(!wrongMoneyDone&&live->coin) t=1;   // once, on purpose, the wrong place
                const float d=aspectDistance(palm,live->pos,aspect);
                setPose(HandPose::Fist);
                if(d>0.05f){ speed=0.7f; goal=live->pos-palmOffset; }               // reach the money with a fist
                else { speed=0.45f; goal=rich.targets()[t].pos-palmOffset; }        // drag it to the target
                break;
            }
            case Stage::FinalTreat: {
                if(treat.phase()==FinalTreatGame::Phase::Intro){ setPose(HandPose::Open); goal=treat.button().center-palmOffset; break; }
                if(treat.phase()==FinalTreatGame::Phase::Complete){   // the ending starts by itself
                    setPose(HandPose::Open); goal=glm::vec2(0.84f,0.92f);
                    break;
                }
                if(treat.phase()==FinalTreatGame::Phase::Casting){ setPose(HandPose::Open); goal=glm::vec2(0.5f,0.92f); treatStep=0; break; }
                stepTime+=dt;
                const auto& slots=treat.slots();
                const auto& runes=treat.runes();
                int k=-1;
                for(size_t i=0;i<slots.size();++i) if(!slots[i].correct){ k=int(i); break; }
                if(k<0) break;
                if(treatStep==0){
                    setPose(HandPose::Open); speed=0.8f;
                    if(slots[k].rune>=0) break;   // a rune is still settling there
                    int want=slots[k].glyph;
                    if(!wrongRuneDone){   // the first attempt uses a decoy on purpose
                        for(const auto& r:runes){
                            bool used=false;
                            for(const auto& s:slots) used=used||s.glyph==r.glyph;
                            if(!used){ want=r.glyph; break; }
                        }
                    }
                    targetRune=-1;
                    for(size_t i=0;i<runes.size();++i)
                        if(runes[i].active&&runes[i].glyph==want&&runes[i].cooldown<=0.0f&&
                           (runes[i].state==FinalTreatGame::RuneState::Floating||runes[i].state==FinalTreatGame::RuneState::Rejected))
                            targetRune=int(i);
                    if(targetRune<0) break;
                    goal=runes[targetRune].pos-pinchOffset;
                    if(glm::length(goal-center)<0.008f&&stepTime>0.3f){ setPose(HandPose::Pinch); treatStep=1; stepTime=0.0f; }
                }else if(treatStep==1){
                    if(targetRune>=0) goal=runes[targetRune].pos-pinchOffset;
                    if(stepTime>0.35f){
                        const bool held=targetRune>=0&&runes[targetRune].state==FinalTreatGame::RuneState::Held;
                        treatStep=held?2:0; stepTime=0.0f;
                        if(!held) setPose(HandPose::Open);
                    }
                }else if(treatStep==2){
                    speed=0.7f;
                    goal=slots[k].pos-pinchOffset;
                    if(arrived()&&stepTime>0.2f){ setPose(HandPose::Open); treatStep=3; stepTime=0.0f; }
                }else if(stepTime>0.9f){
                    if(!wrongRuneDone){ wrongRuneDone=true; std::cout<<"[autoplay] placed a wrong rune on purpose\n"; }
                    treatStep=0; stepTime=0.0f;
                }
                break;
            }
            case Stage::GoHome: setPose(HandPose::Open); break;
        }
        const glm::vec2 d=goal-center;
        const float dist=aspectDistance(goal,center,aspect);
        if(dist>1e-5f) center+=d*std::min(1.0f,speed*dt/dist);
        blend=std::min(1.0f,blend+dt/0.12f);
        out[0]=Hand{}; out[1]=Hand{};
        if(present) out[0]=handFromLandmarks(makeSyntheticHand(center,HAND_SIZE,aspect,poseA,poseB,blend,
                                                                 0.05f*std::sin(stageTime*1.3f)),0.95f);
        out[1]=second;
    }
};

// Shared hint at the bottom of both games.
void drawSwipeHint(Ui& ui,float progress,float time,float alpha){
    const float s=ui.scale();
    const glm::vec2 W=ui.size();
    const glm::vec2 c(W.x*0.5f,W.y-34.0f*s);
    PanelStyle ps;
    ps.top=glm::vec4(0.05f,0.04f,0.10f,0.55f*alpha); ps.bottom=glm::vec4(0.02f,0.02f,0.05f,0.60f*alpha);
    ps.border=glm::vec4(1.0f,1.0f,1.0f,(0.15f+0.5f*progress)*alpha); ps.shadow=0.25f*alpha;
    ps.glow=glm::vec4(0.75f,0.85f,1.0f,0.6f*progress*alpha); ps.glowRadius=14.0f*s;
    ui.panel(c,glm::vec2(118.0f,18.0f)*s,18.0f*s,ps);
    const float bob=std::sin(time*3.0f)*2.0f*s*(1.0f-progress);
    ui.icon(Icon::ArrowUp,c+glm::vec2(-92.0f*s,bob-progress*6.0f*s),10.0f*s,
            glm::vec4(glm::mix(glm::vec3(0.85f),glm::vec3(0.75f,0.95f,1.0f),progress),(0.7f+0.3f*progress)*alpha),
            (2.0f+8.0f*progress)*s);
    TextStyle t; t.color=glm::vec4(1.0f,1.0f,1.0f,(0.65f+0.35f*progress)*alpha); t.shadow.a*=alpha;
    ui.text(Font::Body,"Swipe up to return",c+glm::vec2(10.0f*s,0.0f),14.0f*s,Align::Center,t);
}
void drawStatusDots(Ui& ui,bool camera,bool hands,bool mask,float alpha){
    const float s=ui.scale();
    const glm::vec2 W=ui.size();
    const char* names[3]={"camera","hands","mask"};
    const bool ok[3]={camera,hands,mask};
    float x=W.x-20.0f*s;
    for(int i=2;i>=0;--i){
        TextStyle t; t.color=glm::vec4(1.0f,1.0f,1.0f,0.55f*alpha); t.shadow.a*=alpha;
        const float w=ui.measure(Font::Body,names[i],11.0f*s);
        ui.text(Font::Body,names[i],glm::vec2(x,W.y-14.0f*s),11.0f*s,Align::Right,t);
        x-=w+9.0f*s;
        const glm::vec3 c=ok[i]?glm::vec3(0.3f,1.0f,0.55f):glm::vec3(1.0f,0.35f,0.3f);
        ui.disc(glm::vec2(x,W.y-14.0f*s),3.5f*s,glm::vec4(c,alpha),glm::vec4(c,alpha),glm::vec4(0.0f),0.0f,5.0f*s,glm::vec4(c,0.6f*alpha));
        x-=18.0f*s;
    }
}
void drawPromptPill(Ui& ui,const std::string& text,float time,float alpha){
    if(alpha<=0.0f) return;
    const float s=ui.scale();
    const glm::vec2 W=ui.size();
    const glm::vec2 c(W.x*0.5f,W.y*0.86f);
    const float pulse=0.5f+0.5f*std::sin(time*2.4f);
    const float half=ui.measure(Font::Title,text,24.0f*s)*0.5f+40.0f*s;
    PanelStyle ps;
    ps.top=glm::vec4(0.12f,0.07f,0.18f,0.80f*alpha); ps.bottom=glm::vec4(0.05f,0.03f,0.09f,0.85f*alpha);
    ps.border=glm::vec4(1.0f,0.82f,0.45f,(0.45f+0.3f*pulse)*alpha); ps.borderWidth=1.5f;
    ps.glow=glm::vec4(1.0f,0.7f,0.3f,(0.25f+0.3f*pulse)*alpha); ps.glowRadius=18.0f*s; ps.shadow=0.4f*alpha;
    ui.panel(c,glm::vec2(half,30.0f*s),30.0f*s,ps);
    TextStyle t; t.color=glm::vec4(1.0f,0.93f,0.74f,alpha); t.glow=glm::vec4(1.0f,0.7f,0.3f,(0.3f+0.4f*pulse)*alpha);
    t.glowWidth=6.0f*s; t.shadow.a*=alpha; t.tracking=0.02f;
    ui.text(Font::Title,text,c,24.0f*s,Align::Center,t);
}

// ============================================================ progress ===
// Which wishes are done. Kept for the whole session; with TWGW_PROGRESS=file
// it is also saved to and loaded from that file between runs.
struct Progress { bool rich=false, cutie=false, treat=false, unlockShown=false; };
Progress loadProgress(const char* path){
    Progress p;
    if(!path) return p;
    std::ifstream in(path); std::string key; int v=0;
    while(in>>key>>v){
        if(key=="rich") p.rich=v; else if(key=="cutie") p.cutie=v;
        else if(key=="treat") p.treat=v; else if(key=="unlock_shown") p.unlockShown=v;
    }
    return p;
}
void saveProgress(const char* path,const Progress& p){
    if(!path) return;
    std::ofstream out(path);
    out<<"rich "<<p.rich<<"\ncutie "<<p.cutie<<"\ntreat "<<p.treat<<"\nunlock_shown "<<p.unlockShown<<"\n";
}

// ========================================================== cinematics ===
// Captions in the cinematic before each playable wish. They are the game's own
// short descriptions, not quotes from the film.
// plays alongside them.
struct WishStory { const char* kicker; const char* tagline; const char* instruction; Cue music; };
const WishStory& wishStory(int portal){
    static const WishStory STORIES[3]={
        {"WISH ONE","Beheeg wants money. Lots and lots of money.",
         "Fist pulls the money  \xE2\x80\xA2  Open hand pushes it",Cue::MusicRich},
        {"WISH TWO","Beheeg wants to win her heart.",
         "Touch the pink hearts  \xE2\x80\xA2  Avoid the broken ones",Cue::MusicCutie},
        {"THE LAST WISH","This time Beheeg helps Mared with his certificate.",
         "Pinch a seal  \xE2\x80\xA2  Place it in its numbered circle",Cue::MusicFinalTreat},
    };
    return STORIES[std::clamp(portal,0,2)];
}
void letterbox(Ui& ui,float amount){
    if(amount<=0.0f) return;
    const glm::vec2 W=ui.size();
    const float h=W.y*0.11f*amount;
    PanelStyle bar; bar.top=bar.bottom=glm::vec4(0.0f,0.0f,0.0f,0.96f); bar.border=glm::vec4(0.0f); bar.borderWidth=0.0f;
    bar.shadow=0.0f;
    ui.panel(glm::vec2(W.x*0.5f,h*0.5f-1.0f),glm::vec2(W.x*0.5f+4.0f,h*0.5f+1.0f),0.0f,bar);
    ui.panel(glm::vec2(W.x*0.5f,W.y-h*0.5f+1.0f),glm::vec2(W.x*0.5f+4.0f,h*0.5f+1.0f),0.0f,bar);
}
// Overlay of the cinematic (the portal close-up itself is drawn by PortalManager).
void drawCinematic(Ui& ui,float t,float length,const Portal& p,int portal,float time){
    const WishStory& st=wishStory(portal);
    const glm::vec2 W=ui.size(); const float s=ui.scale();
    const float out=1.0f-smooth01(length-0.4f,length,t);
    letterbox(ui,smooth01(0.0f,0.6f,t));
    const glm::vec3 tint=glm::mix(p.rim,glm::vec3(1.0f),0.25f);
    TextStyle kick; kick.color=glm::vec4(tint,0.9f*smooth01(0.4f,0.8f,t)*out); kick.tracking=0.35f; kick.shadow.a=0.0f;
    ui.text(Font::Bold,st.kicker,glm::vec2(W.x*0.5f,W.y*0.058f),14.0f*s,Align::Center,kick);
    const float ta=smooth01(0.6f,1.1f,t)*out;
    const float rise=(1.0f-smooth01(0.6f,1.2f,t))*14.0f*s;
    TextStyle title; title.color=glm::vec4(1.0f,0.97f,0.92f,ta); title.glow=glm::vec4(p.rim,0.75f*ta);
    title.glowWidth=10.0f*s; title.tracking=0.05f; title.shadow.a*=ta;
    ui.text(Font::Title,p.title,glm::vec2(W.x*0.5f,W.y*0.175f+rise),44.0f*s,Align::Center,title);
    TextStyle tag; tag.color=glm::vec4(1.0f,1.0f,1.0f,0.95f*smooth01(1.2f,1.7f,t)*out); tag.shadow.a*=tag.color.a;
    if(tag.color.a>0.0f){   // subtitle band, so the caption stays readable over the lamp
        PanelStyle band; band.top=band.bottom=glm::vec4(0.0f,0.0f,0.0f,0.55f*tag.color.a); band.border=glm::vec4(0.0f);
        band.shadow=0.0f;
        const float half=ui.measure(Font::Body,st.tagline,22.0f*s)*0.5f+22.0f*s;
        ui.panel(glm::vec2(W.x*0.5f,W.y*0.745f),glm::vec2(half,19.0f*s),19.0f*s,band);
    }
    ui.text(Font::Body,st.tagline,glm::vec2(W.x*0.5f,W.y*0.745f),22.0f*s,Align::Center,tag);
    const float ia=smooth01(2.0f,2.5f,t)*out;
    if(ia>0.0f){
        const glm::vec2 c(W.x*0.5f,W.y*0.825f);
        const float half=ui.measure(Font::Bold,st.instruction,17.0f*s)*0.5f+28.0f*s;
        PanelStyle ps; ps.top=glm::vec4(0.06f,0.04f,0.10f,0.78f*ia); ps.bottom=glm::vec4(0.02f,0.02f,0.05f,0.82f*ia);
        ps.border=glm::vec4(tint,0.6f*ia); ps.glow=glm::vec4(p.rim,0.3f*ia*(0.6f+0.4f*std::sin(time*3.0f))); ps.shadow=0.3f*ia;
        ui.panel(c,glm::vec2(half,20.0f*s),20.0f*s,ps);
        TextStyle it; it.color=glm::vec4(1.0f,0.95f,0.85f,ia); it.shadow.a*=ia;
        ui.text(Font::Bold,st.instruction,c,17.0f*s,Align::Center,it);
    }
}
// The ending: certificate, stamp, final message and the two choices.
void drawEnding(Ui& ui,float t,float time,const DwellButton& toPortals,const DwellButton& restart){
    const glm::vec2 W=ui.size(); const float s=ui.scale();
    const float in=smooth01(0.0f,1.2f,t);
    ui.veil(glm::vec4(0.10f,0.05f,0.12f,0.80f)*in,glm::vec4(0.03f,0.01f,0.04f,0.88f)*in);
    letterbox(ui,smooth01(0.0f,0.8f,t)*0.7f);
    // Light rays behind the certificate.
    ui.glow(W*glm::vec2(0.5f,0.42f),W.y*(0.55f+0.04f*std::sin(time*1.3f)),glm::vec4(1.0f,0.78f,0.40f,0.30f*in));
    // The certificate slides up and settles.
    const float e=1.0f-std::pow(1.0f-smooth01(0.4f,1.6f,t),3.0f);
    if(e>0.0f){
        const glm::vec2 c=W*glm::vec2(0.5f,0.43f)+glm::vec2(0.0f,(1.0f-e)*W.y*0.5f);
        const glm::vec2 half=glm::vec2(290.0f,165.0f)*s;
        PanelStyle paper; paper.top=glm::vec4(1.0f,0.97f,0.88f,0.98f*e); paper.bottom=glm::vec4(0.95f,0.88f,0.72f,0.98f*e);
        paper.border=glm::vec4(0.72f,0.52f,0.20f,e); paper.borderWidth=3.0f*s; paper.glow=glm::vec4(1.0f,0.8f,0.4f,0.5f*e);
        paper.glowRadius=28.0f*s; paper.shadow=0.6f*e;
        ui.panel(c,half,14.0f*s,paper);
        PanelStyle inner=paper; inner.top=inner.bottom=glm::vec4(0.0f); inner.border=glm::vec4(0.72f,0.52f,0.20f,0.6f*e);
        inner.borderWidth=1.2f*s; inner.glow=glm::vec4(0.0f); inner.shadow=0.0f;
        ui.panel(c,half-glm::vec2(12.0f*s),8.0f*s,inner);
        TextStyle head; head.color=glm::vec4(0.36f,0.20f,0.05f,e); head.shadow=glm::vec4(0.0f); head.tracking=0.18f;
        ui.text(Font::Title,"CERTIFICATE",c+glm::vec2(0.0f,-118.0f*s),34.0f*s,Align::Center,head);
        TextStyle body; body.color=glm::vec4(0.30f,0.20f,0.10f,0.9f*e); body.shadow=glm::vec4(0.0f);
        ui.text(Font::Body,"proudly awarded to",c+glm::vec2(0.0f,-76.0f*s),15.0f*s,Align::Center,body);
        TextStyle name=head; name.tracking=0.08f; name.color=glm::vec4(0.22f,0.10f,0.02f,e);
        ui.text(Font::Title,"MARED",c+glm::vec2(0.0f,-30.0f*s),50.0f*s,Align::Center,name);
        ui.text(Font::Body,"with a little magical help from Beheeg",c+glm::vec2(0.0f,18.0f*s),15.0f*s,Align::Center,body);
        // Signature line.
        PanelStyle line; line.top=line.bottom=glm::vec4(0.36f,0.22f,0.08f,0.7f*e); line.border=glm::vec4(0.0f); line.shadow=0.0f;
        const glm::vec2 sig=c+glm::vec2(-140.0f*s,92.0f*s);
        ui.panel(sig,glm::vec2(90.0f*s,0.8f*s),0.5f*s,line);
        TextStyle sigText=body; sigText.color.a=0.85f*e*smooth01(1.4f,1.9f,t);
        ui.text(Font::Title,"Beheeg",sig+glm::vec2(0.0f,-16.0f*s),22.0f*s,Align::Center,sigText);
        ui.text(Font::Body,"the genie's friend",sig+glm::vec2(0.0f,14.0f*s),11.0f*s,Align::Center,body);
        // The stamp lands.
        if(t>=ENDING_STAMP_AT){
            const float u=t-ENDING_STAMP_AT;
            const float scale=1.0f+1.6f*std::exp(-u*14.0f);
            const float a=std::min(1.0f,u*8.0f)*e;
            const glm::vec2 sc=c+glm::vec2(150.0f*s,78.0f*s);
            const float r=54.0f*s*scale;
            ui.disc(sc,r,glm::vec4(0.85f,0.12f,0.12f,0.18f*a),glm::vec4(0.75f,0.08f,0.08f,0.25f*a),
                    glm::vec4(0.78f,0.10f,0.10f,0.95f*a),3.0f*s,0.0f,glm::vec4(0.0f));
            ui.ring(sc,r*0.80f,1.6f*s,glm::vec4(0.78f,0.10f,0.10f,0.9f*a));
            TextStyle st; st.color=glm::vec4(0.75f,0.08f,0.08f,a); st.shadow=glm::vec4(0.0f); st.tracking=0.06f;
            ui.text(Font::Bold,"APPROVED",sc,11.5f*s*scale,Align::Center,st);
            if(u<0.5f) ui.ring(sc,r*(1.0f+u*4.0f),4.0f*s*(1.0f-u*2.0f),glm::vec4(1.0f,0.85f,0.5f,(1.0f-u*2.0f)*e),10.0f*s);
        }
    }
    // Title and final message.
    const float ta=smooth01(2.6f,3.2f,t);
    TextStyle title; title.color=glm::vec4(1.0f,0.93f,0.74f,ta); title.glow=glm::vec4(1.0f,0.72f,0.30f,0.7f*ta);
    title.glowWidth=10.0f*s; title.tracking=0.08f; title.shadow.a*=ta;
    ui.text(Font::Title,"THE WISH GONE WRONG",W*glm::vec2(0.5f,0.075f),34.0f*s,Align::Center,title);
    const float ma=smooth01(3.0f,3.6f,t);
    TextStyle msg; msg.color=glm::vec4(1.0f,0.97f,0.92f,ma); msg.shadow.a*=ma;
    ui.text(Font::Body,"Every wish came true... in its own way.",W*glm::vec2(0.5f,0.715f),21.0f*s,Align::Center,msg);
    TextStyle thanks=msg; thanks.color=glm::vec4(1.0f,0.85f,0.55f,0.9f*ma);
    ui.text(Font::Bold,"Thank you for playing!",W*glm::vec2(0.5f,0.76f),16.0f*s,Align::Center,thanks);
    // Choices.
    const float ba=smooth01(ENDING_BUTTONS_AT,ENDING_BUTTONS_AT+0.5f,t);
    if(ba<=0.0f) return;
    const DwellButton* buttons[2]={&toPortals,&restart};
    const char* labels[2]={"PORTALS","RESTART"};
    const char* hints[2]={"Back to the portals","Start the story again"};
    for(int i=0;i<2;++i){
        const DwellButton& b=*buttons[i];
        const glm::vec2 bc=ui.uvToPx(b.center);
        const float br=b.radius*W.y*(1.0f+0.08f*b.hover);
        ui.disc(bc,br,glm::vec4(1.0f,0.92f,0.62f,ba),glm::vec4(0.88f,0.60f,0.18f,ba),glm::vec4(1.0f,0.97f,0.85f,ba),2.0f*s,
                14.0f*s,glm::vec4(1.0f,0.75f,0.3f,(0.4f+0.5f*b.hover)*ba));
        ui.ring(bc,br*1.25f,5.0f*s,glm::vec4(1.0f,1.0f,1.0f,0.2f*ba));
        ui.ring(bc,br*1.25f,6.0f*s,glm::vec4(1.0f,0.95f,0.8f,ba),10.0f*s,0.0f,b.progress);
        TextStyle bt; bt.color=glm::vec4(0.28f,0.14f,0.02f,ba); bt.shadow=glm::vec4(0.0f);
        ui.text(Font::Bold,labels[i],bc,14.0f*s,Align::Center,bt);
        TextStyle ht; ht.color=glm::vec4(1.0f,1.0f,1.0f,0.75f*ba); ht.shadow.a*=ba;
        ui.text(Font::Body,hints[i],bc+glm::vec2(0.0f,br*1.25f+14.0f*s),13.0f*s,Align::Center,ht);
    }
}
}  // namespace

int main(int argc,char** argv){
    // Audio tools that run without a window.
    for(int i=1;i<argc;++i){
        const std::string arg=argv[i];
        if(arg=="--write-audio-manifest"){
            const std::string path=i+1<argc?argv[i+1]:"assets/audio/AUDIO_MANIFEST.md";
            const auto dir=std::filesystem::path(path).parent_path();
            std::error_code ec;
            if(!dir.empty()) std::filesystem::create_directories(dir,ec);
            if(!writeAudioManifest(path)){ std::cerr<<"Cannot write "<<path<<"\n"; return 1; }
            std::cout<<"Wrote "<<path<<"\n";
            return 0;
        }
        if(arg=="--audio-check"){ AudioManager check; check.init(); check.shutdown(); return 0; }
    }
    if(!glfwInit()){ std::cerr<<"GLFW init failed\n"; return 1; }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR,4); glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR,6);
    glfwWindowHint(GLFW_OPENGL_PROFILE,GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES,4);   // MSAA: smooth lamp edges over the camera feed
    GLFWwindow* window=glfwCreateWindow(WINDOW_W,WINDOW_H,"The Wish Gone Wrong",nullptr,nullptr);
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
    initScenes();
    loadSceneModel("mall",mallModel);
    loadSceneCamera("mall",mallModel,mallCamera);
    Ui ui;
    if(!ui.init()) std::cerr<<"UI fonts missing: text will not be drawn (expected assets/fonts/*.ttf)\n";
    ParticleSystem particles;
    particles.init(4096);
    PortalManager portals;
    portals.initGL();
    RichRichGame rich;
    rich.initGL();
    CutiePatpotiGame cutie;
    cutie.initGL();
    FinalTreatGame treat;
    treat.initGL();
    treat.finale=true;
    std::cout<<"Shaders: "<<(gfx::shaderErrorCount()==0?"all compiled and linked":"ERRORS (see above)")<<"\n";
    AudioManager audio;
    audio.init();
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
    const auto appStart=lastTime;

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
    std::array<glm::vec2,4> smoothedMarkerCorners{}, targetRubCorners{};
    bool haveRubRegion=false;
    uint32_t rubRegionSequence=0;
    std::chrono::steady_clock::time_point rubRegionLastSeen{},rubRegionReacquired{};

    // Hands: filters, gesture classification and the swipe detectors.
    OneEuroFilter handXFilters[2],handYFilters[2];
    OneEuroFilter landmarkXFilters[2][21],landmarkYFilters[2][21];
    HandCursorState handCursors[2];
    GestureTracker gestures[2];
    SwipeUpDetector swipes[2];
    SwipeParams swipeParams;
    swipeParams.startBelow=0.60f; swipeParams.endAbove=0.24f; swipeParams.minTravel=0.32f;
    std::array<HandState,2> handStates{};
    std::array<Landmarks,2> lastHandLandmarks{};
    std::array<std::chrono::steady_clock::time_point,2> lastHandSeenAt{};
    std::array<bool,2> snapPinched{};
    std::array<std::chrono::steady_clock::time_point,2> snapPinchSeen{};

    // Story state.
    Stage stage=Stage::WaitSnap;
    auto stageStart=std::chrono::steady_clock::now();
    Stage homeFrom=Stage::RichRich;
    int enteringPortal=-1;
    bool awakenPulseDone=false;
    std::chrono::steady_clock::time_point homeRevealStart{}, pulseAt{};
    glm::vec3 lampPos(0.0f);
    float lampAngle=0.0f, lampScale=1.0f;
    float lampHide=1.0f, lampGlow=0.0f, wobbleZ=0.0f, wobbleX=0.0f, lampHop=0.0f;
    float emitCarry=0.0f, sparkCarry=0.0f, touchCharge=0.0f;
    glm::vec2 lampUv(0.5f), lampScreenPx(0.0f); float lampRadiusPx=80.0f;
    AutoplayBot bot;
    bot.enabled=std::getenv("TWGW_AUTOPLAY")!=nullptr;
    const bool autoplayQuit=std::getenv("TWGW_AUTOPLAY_QUIT")!=nullptr;
    if(bot.enabled){ bot.calibrate(float(WINDOW_W)/float(WINDOW_H)); std::cout<<"[autoplay] synthetic hands are driving the experience\n"; }

    // Progression: RICH RICH and CUTIE PATPOTI open THE FINAL TREAT.
    const char* progressPath=std::getenv("TWGW_PROGRESS");
    Progress progress=loadProgress(progressPath);
    auto applyProgress=[&](){
        portals.setCompleted(PortalId::RichRich,progress.rich);
        portals.setCompleted(PortalId::CutiePatpoti,progress.cutie);
        portals.setCompleted(PortalId::FinalTreat,progress.treat);
        if(!portals.unlocking())
            portals.setState(PortalId::FinalTreat,progress.rich&&progress.cutie&&progress.unlockShown?PortalState::Playable
                                                                                                    :PortalState::Locked);
        portals.setLockHint("RICH RICH",progress.rich,"CUTIE PATPOTI",progress.cutie);
    };
    applyProgress();
    bool returnWithCompletion=false, pendingCompleteSound=false, restartAfterHome=false;
    float finaleTimer=-1.0f;
    // Cinematic, ending and sound bookkeeping.
    float endingClock=0.0f, dimSent=1.0f;
    bool endingStamped=false, ambienceOn=false;
    bool materializePlayed=false, shakePlayed=false, wasTouching=false;
    bool lampHumOn=false, lampRubOn=false, endingConfetti=false;
    // Portal clips: the portal under a hand plays its own clip on the exclusive
    // audio channel. Locked / coming-soon portals play it while hovered; a
    // playable one opens when its clip has finished (ENTER skips the wait).
    struct PortalClipState {
        int portal=-1;          // the portal being hovered
        float hoverFor=0.0f;    // seconds on it (a short debounce avoids triggers from a passing hand)
        bool started=false;
        uint32_t token=0;       // exclusive-channel token, 0 = no clip (missing / no audio output)
        float fallback=0.0f;    // without a clip: plain dwell timer
        void reset(){ *this=PortalClipState{}; }
    } clipHover;
    // The chime answers a hand at once; the clip waits a moment so a hand
    // passing over a portal on its way elsewhere does not start it.
    constexpr float PORTAL_CLIP_DEBOUNCE=0.3f;
    bool portalMusicLogged=false;
    // A different hover tone per portal (semitones), so each one sounds like itself.
    constexpr std::array<int,PortalManager::COUNT> PORTAL_HOVER_SEMITONES{0,4,7,-3,-5,2,9,-7};
    portals.setExternalDwell(true);
    DwellButton endPortals, endRestart;
    endPortals.center={0.38f,0.865f}; endRestart.center={0.62f,0.865f};
    for(DwellButton* b:{&endPortals,&endRestart}){ b->radius=0.055f; b->dwellSeconds=1.0f; }
    bool endPortalsHover=false, endRestartHover=false;
    std::chrono::steady_clock::time_point invalidAt{};
    auto onEvent=[&](GameEvent e){
        switch(e){
            case GameEvent::ButtonHover: audio.play(Cue::UiHover); break;
            case GameEvent::ButtonConfirm: audio.play(Cue::UiConfirm); break;
            case GameEvent::RichServe: audio.play(Cue::RichServe); break;
            case GameEvent::RichCoin: audio.play(Cue::RichCoin); break;
            case GameEvent::RichCash: audio.play(Cue::RichCash); break;
            case GameEvent::RichWrong: audio.play(Cue::RichWrong); break;
            case GameEvent::RichHalfway: audio.play(Cue::RichHalfway); break;
            case GameEvent::RichVictory:
                audio.play(Cue::RichVictory);
                if(!progress.rich) std::cout<<"[progress] RICH RICH completed\n";
                progress.rich=true; returnWithCompletion=true; saveProgress(progressPath,progress); break;
            case GameEvent::CutieHeart: audio.play(Cue::CutieHeart); break;
            case GameEvent::CutieGolden: audio.play(Cue::CutieGolden); break;
            case GameEvent::CutieWrong: audio.play(Cue::CutieWrong); break;
            case GameEvent::CutieMilestone: audio.play(Cue::CutieMilestone); break;
            case GameEvent::CutieVictory:
                audio.play(Cue::CutieVictory);
                if(!progress.cutie) std::cout<<"[progress] CUTIE PATPOTI completed\n";
                progress.cutie=true; returnWithCompletion=true; saveProgress(progressPath,progress); break;
            case GameEvent::TreatPickup: audio.play(Cue::TreatPickup); break;
            case GameEvent::TreatPlace: audio.play(Cue::TreatPlace); break;
            case GameEvent::TreatWrong: audio.play(Cue::TreatWrong); break;
            case GameEvent::TreatStamp: audio.play(Cue::TreatStamp); break;
            case GameEvent::TreatVictory:
                audio.play(Cue::TreatVictory);
                std::cout<<"[progress] THE FINAL TREAT completed: the ending follows\n";
                progress.treat=true; saveProgress(progressPath,progress); finaleTimer=FINALE_DELAY_SECONDS; break;
            case GameEvent::PortalsEmerge: audio.play(Cue::PortalsEmerge); break;
            case GameEvent::PortalHover: break;   // the hover chime and clip are played by the portal clip logic below
            case GameEvent::PortalLockedTouch: audio.play(Cue::PortalLocked); std::cout<<"[portals] THE FINAL TREAT is locked\n"; break;
            case GameEvent::PortalComingSoonTouch: audio.play(Cue::PortalComingSoon); std::cout<<"[portals] coming soon\n"; break;
            case GameEvent::PortalSelected: audio.play(Cue::PortalSelect); break;
            case GameEvent::PortalUnlocked:
                audio.play(Cue::PortalUnlock);
                std::cout<<"[progress] THE FINAL TREAT is unlocked\n"; break;
        }
    };

    auto keyEdge=[&](int key){
        const bool d=glfwGetKey(window,key)==GLFW_PRESS;
        const bool e=d&&!keyPrev[key]; keyPrev[key]=d; return e;
    };
    auto enterStage=[&](Stage next,std::chrono::steady_clock::time_point at,float aspect){
        std::cout<<"[stage] "<<stageName(next)<<"\n"<<std::flush;
        const Stage previous=stage;
        stage=next; stageStart=at;
        // A portal clip never outlives the portal screen (ENTER, a number key or
        // the clip's own end all lead out of it).
        if(previous==Stage::Portals&&next!=Stage::Portals){ audio.stopExclusive(0.15f); clipHover.reset(); }
        for(auto& p:snapPinched) p=false;
        for(auto& s:swipes) s.reset();
        if(next==Stage::WaitSnap){
            lampPos=glm::vec3(0.0f); lampScale=1.0f; lampHide=1.0f; lampGlow=0.0f;
            particles.clear();
        }
        if(next==Stage::Summon){
            lampPos=glm::vec3(0.0f); lampScale=0.92f; lampHide=1.0f; lampGlow=0.0f; emitCarry=0.0f;
            audio.play(Cue::SmokeAppear); materializePlayed=false;
        }
        if(next==Stage::WaitTouch){ touchCharge=0.0f; lampHide=0.0f; lampGlow=0.0f; wasTouching=false; }
        if(next==Stage::Awaken){ awakenPulseDone=false; shakePlayed=false; }
        if(next==Stage::Portals) applyProgress();
        if(next==Stage::Portals&&previous!=Stage::GoHome) portals.begin(lampUv,aspect,false);
        if(next==Stage::Cinematic){
            audio.play(Cue::TransitionWhoosh);
        }
        if(next==Stage::EnterGame) audio.play(Cue::PortalEnter);
        if(next==Stage::RichRich){ particles.clear(); rich.reset(aspect); }
        if(next==Stage::CutiePatpoti){ particles.clear(); cutie.reset(aspect); }
        if(next==Stage::FinalTreat){ particles.clear(); treat.reset(aspect); finaleTimer=-1.0f; }
        if(next==Stage::Ending){
            particles.clear(); finaleTimer=-1.0f; endingClock=0.0f; endingStamped=false;
            endPortals.reset(); endRestart.reset(); endPortalsHover=endRestartHover=false;
            audio.play(Cue::FinalCinematic);
            endingConfetti=false;
        }
    };
    // Development shortcuts: TWGW_START=awaken|portals|unlock|rich|cutie|treat|ending jumps ahead
    // (unlock = portals with both first wishes done, to see the unlock);
    // TWGW_SCREENSHOT=file.png saves one frame after TWGW_SCREENSHOT_AFTER
    // seconds (default 3) and quits; TWGW_SHOTS="t1,t2,..." with
    // TWGW_SHOT_PREFIX saves several frames; TWGW_QUIT_AFTER=seconds quits.
    const float startAspect=float(WINDOW_W)/float(WINDOW_H);
    if(const char* start=std::getenv("TWGW_START")){
        const std::string v=start;
        const auto t0=std::chrono::steady_clock::now();
        if(v=="awaken"){ lampHide=0.0f; enterStage(Stage::Awaken,t0,startAspect); }
        if(v=="unlock"){ progress.rich=progress.cutie=true; progress.unlockShown=false; }
        if(v=="portals"||v=="unlock"){ lampHide=0.0f; lampPos.y=FALLBACK_PORTAL_LAMP_Y; lampScale=FALLBACK_PORTAL_LAMP_SCALE;
                               lampUv=glm::vec2(0.5f,0.8f); enterStage(Stage::Portals,t0,startAspect); }
        else if(v=="rich") enterStage(Stage::RichRich,t0,startAspect);
        else if(v=="cutie") enterStage(Stage::CutiePatpoti,t0,startAspect);
        else if(v=="treat") enterStage(Stage::FinalTreat,t0,startAspect);
        else if(v=="ending"){ progress.rich=progress.cutie=progress.treat=progress.unlockShown=true; applyProgress();
                              enterStage(Stage::Ending,t0,startAspect); }
    }else enterStage(Stage::WaitSnap,std::chrono::steady_clock::now(),startAspect);
    const char* screenshotPath=std::getenv("TWGW_SCREENSHOT");
    const char* shotDelay=std::getenv("TWGW_SCREENSHOT_AFTER");
    const float screenshotAfter=shotDelay?std::max(0.5f,std::strtof(shotDelay,nullptr)):3.0f;
    std::vector<float> shotTimes;
    if(const char* list=std::getenv("TWGW_SHOTS")){
        std::string v=list; size_t at=0;
        while(at<v.size()){ const size_t comma=v.find(',',at); shotTimes.push_back(std::strtof(v.substr(at,comma-at).c_str(),nullptr)); if(comma==std::string::npos) break; at=comma+1; }
    }
    const std::string shotPrefix=std::getenv("TWGW_SHOT_PREFIX")?std::getenv("TWGW_SHOT_PREFIX"):"shot_";
    size_t nextShot=0;
    const char* quitAfterEnv=std::getenv("TWGW_QUIT_AFTER");
    const float quitAfter=quitAfterEnv?std::strtof(quitAfterEnv,nullptr):0.0f;
    seenSnapCount=snapListener.snapCount.load();
    float titleTimer=0.0f;
    int frames=0; float frameTimeSum=0.0f, worstFrame=0.0f;

    while(!glfwWindowShouldClose(window)){
        glfwPollEvents();
        auto now=std::chrono::steady_clock::now();
        float dt=std::chrono::duration<float>(now-lastTime).count(); lastTime=now;
        const float appTime=std::chrono::duration<float>(now-appStart).count();
        if(appTime>1.0f){ ++frames; frameTimeSum+=dt; worstFrame=std::max(worstFrame,dt); }
        dt=std::min(dt,0.1f);
        int fbW=WINDOW_W,fbH=WINDOW_H; glfwGetFramebufferSize(window,&fbW,&fbH);
        const float aspect=float(fbW)/float(std::max(fbH,1));
        const float stageTime=secondsSince(stageStart);
        if(keyEdge(GLFW_KEY_M)) anchoringEnabled=!anchoringEnabled;
        // Volume: F5/F6 music, F7/F8 sound effects, F9 mute. F10 resets progress, U marks both wishes done.
        if(keyEdge(GLFW_KEY_F5)) audio.setVolume(Bus::Music,audio.volume(Bus::Music)-0.1f);
        if(keyEdge(GLFW_KEY_F6)) audio.setVolume(Bus::Music,audio.volume(Bus::Music)+0.1f);
        if(keyEdge(GLFW_KEY_F7)){ audio.setVolume(Bus::Sfx,audio.volume(Bus::Sfx)-0.1f); audio.setVolume(Bus::Voice,audio.volume(Bus::Sfx)); }
        if(keyEdge(GLFW_KEY_F8)){ audio.setVolume(Bus::Sfx,audio.volume(Bus::Sfx)+0.1f); audio.setVolume(Bus::Voice,audio.volume(Bus::Sfx)); }
        if(keyEdge(GLFW_KEY_F9)) audio.toggleMute();
        if(keyEdge(GLFW_KEY_F10)){ progress=Progress{}; saveProgress(progressPath,progress); applyProgress(); std::cout<<"[progress] reset\n"; }
        if(keyEdge(GLFW_KEY_U)&&!progress.unlockShown){
            progress.rich=progress.cutie=true; saveProgress(progressPath,progress); applyProgress();
            std::cout<<"[progress] test: both wishes marked as completed\n";
        }
        if(keyEdge(GLFW_KEY_O)) showHandMaskDebug=!showHandMaskDebug;
        const bool shiftHeld=glfwGetKey(window,GLFW_KEY_LEFT_SHIFT)==GLFW_PRESS||
                             glfwGetKey(window,GLFW_KEY_RIGHT_SHIFT)==GLFW_PRESS;
        if(!shiftHeld&&keyEdge(GLFW_KEY_D)) handDebugMode=!handDebugMode;
        // In the mall: Shift + W/A/S/D/Q/E moves the camera, Shift + arrows looks
        // around, Shift + [ / ] zooms, Shift + P saves it to assets/models/mall.cam.
        if(stage==Stage::RichRich&&shiftHeld){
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

        // ---- Hands --------------------------------------------------------
        Hand h[2]; { std::lock_guard<std::mutex> lock(handMutex); h[0]=hands[0]; h[1]=hands[1]; }
        const int64_t handSeen=lastHandDataMs.load();
        if(handSeen==0 || networkNowMs()-handSeen>250){ h[0]=Hand{}; h[1]=Hand{}; }
        if(bot.enabled) bot.update(dt,stage,aspect,lampUv,portals,rich,cutie,treat,std::getenv("TWGW_AUTOPLAY_RESTART")?endRestart:endPortals,h);
        const Hand rawHands[2]={h[0],h[1]};   // unfiltered, for the fast snap gesture
        for(int i=0;i<2;++i) if(h[i].present){
            const float missingFor=handCursors[i].initialized
                ?std::chrono::duration<float>(now-handCursors[i].lastSeen).count():0.0f;
            if(missingFor>0.4f){   // a hand that comes back starts its filters fresh
                handXFilters[i]=OneEuroFilter{}; handYFilters[i]=OneEuroFilter{};
                for(int l=0;l<21;++l){ landmarkXFilters[i][l]=OneEuroFilter{}; landmarkYFilters[i][l]=OneEuroFilter{}; }
            }
            h[i].x=handXFilters[i].update(h[i].x,dt);
            h[i].y=handYFilters[i].update(h[i].y,dt);
            for(int landmark=0;landmark<21;++landmark){
                h[i].landmarks[landmark].x=landmarkXFilters[i][landmark].update(h[i].landmarks[landmark].x,dt);
                h[i].landmarks[landmark].y=landmarkYFilters[i][landmark].update(h[i].landmarks[landmark].y,dt);
            }
            h[i].indexTipX=h[i].landmarks[8].x;
            h[i].indexTipY=h[i].landmarks[8].y;
            handCursors[i].initialized=true;
            handCursors[i].position=glm::vec2(h[i].indexTipX,h[i].indexTipY);
            handCursors[i].lastSeen=now;
        }
        for(int i=0;i<2;++i){
            HandSample sample;
            sample.present=h[i].present&&h[i].confidence>=0.55f;
            sample.confidence=h[i].confidence;
            sample.lm=h[i].landmarks;
            gestures[i].update(sample,aspect,dt);
            handStates[i]=gestures[i].state();
            if(sample.present){ lastHandLandmarks[i]=h[i].landmarks; lastHandSeenAt[i]=now; }
        }

        // ---- Marker pose (unchanged anchoring) -----------------------------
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
                float speed=0.0f, angularSpeed=0.0f;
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
            filteredMarkerRotation=glm::normalize(glm::slerp(filteredMarkerRotation,targetMarkerRotation,blend));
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
        // Look-dev keys (no hands needed to evaluate the look).
        if(keyEdge(GLFW_KEY_T)){ turntableOn=!turntableOn; std::cout<<"Turntable "<<(turntableOn?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_L)){ lightEstimation=!lightEstimation; std::cout<<"Light estimation "<<(lightEstimation?"ON":"OFF")<<"\n"; }
        if(!shiftHeld&&keyEdge(GLFW_KEY_S)){ shadowsEnabled=!shadowsEnabled; std::cout<<"Shadows "<<(shadowsEnabled?"ON":"OFF")<<"\n"; }
        if(keyEdge(GLFW_KEY_G)){ groundShadow=!groundShadow; std::cout<<"Ground shadow "<<(groundShadow?"ON":"OFF")<<"\n"; }
        if(!shiftHeld&&glfwGetKey(window,GLFW_KEY_UP)==GLFW_PRESS)   exposure*=std::exp(dt*0.8f);
        if(!shiftHeld&&glfwGetKey(window,GLFW_KEY_DOWN)==GLFW_PRESS) exposure*=std::exp(-dt*0.8f);
        exposure=std::clamp(exposure,0.2f,4.0f);

        // ---- Camera frame and hand mask uploads ----------------------------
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

        // ---- Lamp transform: placement, awakening wobble ------------------
        auto lampWorldScale=[&](){ return markerAnchored?modelScale*(0.12f/1.15f)*lampScale:modelScale*.80f*lampScale; };
        auto buildLampModel=[&](){
            glm::mat4 m(1.0f);
            const float s=lampWorldScale();
            const glm::mat4 wobble=glm::rotate(glm::mat4(1.0f),wobbleZ,glm::vec3(0,0,1))*
                                   glm::rotate(glm::mat4(1.0f),wobbleX,glm::vec3(1,0,0));
            if(markerAnchored){
                // The wobble pivots on the base, so the lamp rocks on the marker.
                m=glm::translate(m,lampPos+glm::vec3(0.0f,lampHop*s*8.0f,0.0f));
                m*=wobble;
                m=glm::translate(m,glm::vec3(0.0f,s*(modelCenter.y-modelLo.y),0.0f));
                m=glm::rotate(m,lampAngle,glm::vec3(0,1,0));
            }else{
                m=glm::translate(m,glm::vec3(lampPos.x,lampPos.y+lampHop,0.0f));
                m*=wobble;
                m=glm::rotate(m,glm::radians(-12.0f)+turntableAngle,glm::vec3(0,1,0));
            }
            m=glm::scale(m,glm::vec3(s));
            m=glm::translate(m,-modelCenter);
            return m;
        };
        auto projectWorldPoint=[&](const glm::vec3& p){
            const glm::vec4 clip=projection*view*glm::vec4(p,1.0f);
            if(clip.w<=0.0001f) return glm::vec2(-10.0f);
            return glm::vec2(clip.x/clip.w*.5f+.5f,.5f-clip.y/clip.w*.5f);
        };
        {
            const glm::mat4 m=buildLampModel();
            const glm::vec3 center=glm::vec3(m*glm::vec4(modelCenter,1.0f));
            const float radius=.5f*glm::length(modelHi-modelLo)*lampWorldScale();
            const glm::vec3 right=glm::normalize(glm::vec3(glm::inverse(view)*glm::vec4(1,0,0,0)));
            const glm::vec2 c=projectWorldPoint(center), edge=projectWorldPoint(center+right*radius);
            if(c.x>-1.0f&&c.x<2.0f&&c.y>-1.0f&&c.y<2.0f) lampUv=c;
            lampScreenPx=lampUv*glm::vec2(fbW,fbH);
            lampRadiusPx=std::clamp(glm::length(glm::vec2((edge.x-c.x)*fbW,(edge.y-c.y)*fbH)),12.0f,float(fbH));
        }

        // ---- Snap: microphone click or a camera thumb+middle snap ----------
        const bool gameIntroOver=stageTime>=SCENE_INTRO_SECONDS;
        const bool listeningForSnap=stage==Stage::WaitSnap||
            (stage==Stage::RichRich&&gameIntroOver&&rich.listensForSnap())||
            (stage==Stage::CutiePatpoti&&gameIntroOver&&cutie.listensForSnap())||
            (stage==Stage::FinalTreat&&gameIntroOver&&treat.listensForSnap());
        // The microphone only listens on the opening screen, where no music
        // plays (music and effects would trigger it); in the games the camera
        // snap gesture still works.
        snapListener.armed=stage==Stage::WaitSnap;
        bool snapped=false;
        if(listeningForSnap){
            snapped=keyEdge(GLFW_KEY_SPACE);   // keyboard stand-in for testing
            const uint32_t micSnaps=snapListener.snapCount.load();
            if(micSnaps!=seenSnapCount){
                seenSnapCount=micSnaps;
                if(stage==Stage::WaitSnap){ snapped=true; std::cout<<"Snap heard\n"; }
            }
            for(int i=0;i<2;++i){
                const Hand& rawHand=rawHands[i];
                if(rawHand.present&&rawHand.confidence>=0.55f){
                    auto at=[&](int k){ return glm::vec2(rawHand.landmarks[k].x*aspect,rawHand.landmarks[k].y); };
                    const float palm=std::max(glm::length(at(9)-at(0)),1e-3f);
                    const float gap=glm::length(at(4)-at(12))/palm;
                    if(gap<0.35f){ snapPinched[i]=true; snapPinchSeen[i]=now; }
                    else if(snapPinched[i]){
                        if(secondsSince(snapPinchSeen[i])>GESTURE_SNAP_WINDOW_SECONDS) snapPinched[i]=false;
                        else if(gap>0.80f){ snapPinched[i]=false; snapped=true; std::cout<<"Snap gesture seen (hand "<<i+1<<")\n"; }
                    }
                }else snapPinched[i]=false;
            }
        }else{ seenSnapCount=snapListener.snapCount.load(); for(auto& p:snapPinched) p=false; }

        // ---- Story --------------------------------------------------------
        const float time=appTime;
        if(stage==Stage::WaitSnap&&snapped){ audio.play(Cue::Snap); enterStage(Stage::Summon,now,aspect); }

        if(stage==Stage::Summon){
            const float t=secondsSince(stageStart);
            const float reveal=smooth01(SUMMON_REVEAL_START,SUMMON_REVEAL_END,t);
            if(!materializePlayed&&t>=SUMMON_REVEAL_START){ materializePlayed=true; audio.play(Cue::LampMaterialize); }
            lampHide=1.0f-reveal;
            lampScale=0.92f+0.08f*reveal;
            lampGlow=0.0f;   // the lamp stays dark until it is touched
            // Magical smoke: a burst at the snap, then a swirling column that
            // tapers off; later puffs live shorter so the cloud clears.
            const float lampH=std::clamp(lampRadiusPx/float(std::max(fbH,1)),0.04f,0.35f);
            const float sizeK=std::clamp(lampH/0.18f,0.45f,1.4f);
            if(t<0.05f&&emitCarry==0.0f){
                for(int k=0;k<45;++k){
                    Particle* p=particles.emit(); if(!p) break;
                    const float a=particles.random01()*6.2831853f, sp=(0.12f+particles.random01()*0.25f)*sizeK;
                    p->pos=lampUv; p->vel={std::cos(a)*sp/aspect,std::sin(a)*sp*0.7f-0.05f};
                    p->drag=1.6f; p->buoyancy=0.04f; p->turbulence=0.12f;
                    p->swirlCenter=lampUv; p->swirl=0.08f;
                    p->size=(0.03f+particles.random01()*0.03f)*sizeK; p->growth=0.045f*sizeK;
                    p->life=1.3f+particles.random01()*1.0f;
                    p->rotation=particles.random01()*6.28f; p->spin=(particles.random01()-0.5f)*0.8f;
                    p->kind=ParticleKind::Smoke; p->layer=particles.random01()<0.35f?1:0;
                    p->color=glm::vec4(glm::mix(glm::vec3(0.80f,0.76f,0.88f),glm::vec3(0.62f,0.48f,0.86f),particles.random01()*0.6f),0.32f);
                    p->fadeIn=0.05f;
                }
                emitCarry=0.001f;
            }
            if(t<SUMMON_EMIT_SECONDS){
                const float rate=170.0f*smooth01(0.0f,0.3f,t)*(1.0f-smooth01(1.5f,SUMMON_EMIT_SECONDS,t));
                emitCarry+=rate*dt;
                const float lifeK=1.0f-0.45f*smooth01(1.0f,SUMMON_EMIT_SECONDS,t);
                while(emitCarry>=1.0f){
                    emitCarry-=1.0f;
                    Particle* p=particles.emit(); if(!p) break;
                    const glm::vec2 jitter=particles.randomInDisc(0.05f*sizeK);
                    p->pos=lampUv+glm::vec2(jitter.x/aspect,jitter.y+0.03f*sizeK);
                    p->vel={(particles.random01()-0.5f)*0.16f*sizeK/aspect,-(0.05f+particles.random01()*0.13f)*sizeK};
                    p->swirlCenter=lampUv; p->swirl=(0.09f+particles.random01()*0.12f)*sizeK;
                    p->buoyancy=0.05f*sizeK; p->drag=0.5f; p->turbulence=0.14f*sizeK;
                    p->size=(0.022f+particles.random01()*0.03f)*sizeK; p->growth=(0.03f+particles.random01()*0.045f)*sizeK;
                    p->life=(1.8f+particles.random01()*1.8f)*lifeK;
                    p->rotation=particles.random01()*6.28f; p->spin=(particles.random01()-0.5f)*0.8f;
                    p->kind=ParticleKind::Smoke; p->layer=particles.random01()<0.35f?1:0;
                    if(p->layer==1&&t>SUMMON_REVEAL_START) p->life*=0.6f;   // keep the lamp visible as it forms
                    glm::vec3 c=glm::mix(glm::vec3(0.80f,0.76f,0.88f),glm::vec3(0.60f,0.44f,0.88f),particles.random01()*0.7f);
                    if(particles.random01()<0.18f) c=glm::mix(c,glm::vec3(1.0f,0.82f,0.52f),0.6f);   // lit by the lamp
                    p->color=glm::vec4(c,0.18f+particles.random01()*0.16f);
                }
                sparkCarry+=dt*30.0f;
                while(sparkCarry>=1.0f){
                    sparkCarry-=1.0f;
                    Particle* p=particles.emit(); if(!p) break;
                    const glm::vec2 j=particles.randomInDisc(0.10f*sizeK);
                    p->pos=lampUv+glm::vec2(j.x/aspect,j.y);
                    p->vel={0.0f,-0.06f}; p->swirlCenter=lampUv; p->swirl=0.15f*sizeK; p->turbulence=0.1f;
                    p->size=0.006f+particles.random01()*0.008f; p->life=0.8f+particles.random01()*0.8f;
                    p->kind=ParticleKind::Mote; p->layer=1; p->color={1.0f,0.82f,0.45f,0.9f};
                }
            }
            const size_t smokeLeft=particles.count(ParticleKind::Smoke);
            if((t>=SUMMON_MIN_SECONDS&&smokeLeft<12)||t>=SUMMON_MAX_SECONDS) enterStage(Stage::WaitTouch,now,aspect);
        }

        wobbleZ=wobbleX=lampHop=0.0f;
        // ---- Touch the lamp to wake it ---------------------------------------
        // A hand touches the lamp when a fingertip or the palm lies on the
        // lamp's silhouette on screen (an ellipse around it: the lamp is long
        // and low), or, with a marker, on the marker the lamp stands on.
        bool lampTouched=false;
        if(stage==Stage::WaitTouch){
            lampHide=0.0f;
            const glm::vec2 px{float(fbW),float(fbH)};
            const glm::vec2 halfAxes(lampRadiusPx*0.95f,lampRadiusPx*0.60f);
            for(int i=0;i<2&&!lampTouched;++i){
                const HandState& hs=handStates[i];
                if(!hs.present) continue;
                const int points[]={4,8,12,16,20,9};
                for(int k:points){
                    const glm::vec2 p=k==9?hs.palm:glm::vec2(hs.lm[k]);
                    const glm::vec2 d=(p*px-lampScreenPx)/halfAxes;
                    const bool onMarker=markerRegionActive&&pointInMarkerQuad(p,smoothedMarkerCorners);
                    if(glm::dot(d,d)<1.0f||onMarker){ lampTouched=true; break; }
                }
            }
            if(lampTouched&&!wasTouching) audio.play(Cue::LampTouch);
            wasTouching=lampTouched;
            if(keyEdge(GLFW_KEY_ENTER)) touchCharge=1.0f;   // keyboard stand-in for testing
            touchCharge=lampTouched?std::min(1.0f,touchCharge+dt/TOUCH_CHARGE_SECONDS)
                                   :std::max(0.0f,touchCharge-dt/(TOUCH_CHARGE_SECONDS*1.5f));
            // Feedback while the hand rests on it: the gold warms up and quivers.
            lampGlow=0.55f*touchCharge;
            const float ts=secondsSince(stageStart);
            wobbleZ=touchCharge*0.02f*std::sin(ts*26.0f);
            sparkCarry+=dt*30.0f*touchCharge;
            while(sparkCarry>=1.0f){
                sparkCarry-=1.0f;
                Particle* p=particles.emit(); if(!p) break;
                const glm::vec2 j=particles.randomInDisc(lampRadiusPx/float(std::max(fbH,1))*0.7f);
                p->pos=lampUv+glm::vec2(j.x/aspect,j.y*0.6f);
                p->vel={0.0f,-0.06f-particles.random01()*0.06f}; p->turbulence=0.08f;
                p->size=0.005f+particles.random01()*0.007f; p->life=0.8f+particles.random01()*0.6f;
                p->kind=ParticleKind::Mote; p->layer=1; p->color={1.0f,0.85f,0.5f,0.9f};
            }
            if(touchCharge>=1.0f){ std::cout<<"Lamp touched\n"; enterStage(Stage::Awaken,now,aspect); }
        }
        if(stage==Stage::Awaken){
            const float t=secondsSince(stageStart);
            lampHide=0.0f;
            // Glow builds, peaks with the golden pulse, then settles.
            const float build=smooth01(0.15f,1.6f,t);
            if(!shakePlayed&&t>=0.4f){ shakePlayed=true; audio.play(Cue::LampShake); }
            const float pulse=std::exp(-std::pow((t-AWAKEN_PULSE_AT)*4.0f,2.0f));
            lampGlow=build*(0.85f-0.45f*smooth01(AWAKEN_PULSE_AT+0.2f,AWAKEN_SECONDS,t))+1.3f*pulse;
            // Awakening tremble: grows, quickens, then calms right after the pulse.
            const float env=smooth01(0.4f,1.3f,t)*(1.0f-smooth01(AWAKEN_PULSE_AT-0.05f,AWAKEN_PULSE_AT+0.45f,t));
            const float f=18.0f+10.0f*smooth01(0.4f,2.0f,t);
            wobbleZ=env*0.05f*(0.65f*std::sin(t*f)+0.35f*std::sin(t*f*1.73f+1.3f));
            wobbleX=env*0.025f*std::sin(t*f*0.71f+0.4f);
            lampHop=env*0.012f*std::abs(std::sin(t*f*0.5f));
            if(!awakenPulseDone&&t>=AWAKEN_PULSE_AT){
                awakenPulseDone=true; pulseAt=now; audio.play(Cue::LampAwaken);
                for(int k=0;k<110;++k){
                    Particle* p=particles.emit(); if(!p) break;
                    const float a=particles.random01()*6.2831853f, sp=0.2f+particles.random01()*0.7f;
                    p->pos=lampUv; p->vel={std::cos(a)*sp/aspect,std::sin(a)*sp};
                    p->drag=2.2f; p->life=0.7f+particles.random01()*0.8f;
                    p->size=0.008f+particles.random01()*0.018f;
                    p->kind=k%3==0?ParticleKind::Spark:ParticleKind::Glow; p->layer=1;
                    p->color={1.0f,0.78f+0.2f*particles.random01(),0.35f,1.0f}; p->fadeIn=0.02f;
                }
            }
            sparkCarry+=dt*25.0f*build;
            while(sparkCarry>=1.0f){   // golden motes rising off the waking lamp
                sparkCarry-=1.0f;
                Particle* p=particles.emit(); if(!p) break;
                const glm::vec2 j=particles.randomInDisc(lampRadiusPx/float(fbH)*0.8f);
                p->pos=lampUv+glm::vec2(j.x/aspect,j.y);
                p->vel={0.0f,-0.08f-particles.random01()*0.08f}; p->turbulence=0.08f;
                p->size=0.005f+particles.random01()*0.008f; p->life=1.0f+particles.random01();
                p->kind=ParticleKind::Mote; p->layer=1; p->color={1.0f,0.85f,0.5f,0.9f};
            }
            // Without a marker the lamp settles low so the portals have room.
            if(!markerAnchored){
                const float settle=smooth01(AWAKEN_PULSE_AT+0.4f,AWAKEN_SECONDS,t);
                lampPos.y=glm::mix(0.0f,FALLBACK_PORTAL_LAMP_Y,settle);
                lampScale=glm::mix(1.0f,FALLBACK_PORTAL_LAMP_SCALE,settle);
            }
            if(t>=AWAKEN_SECONDS) enterStage(Stage::Portals,now,aspect);
        }
        if(stage==Stage::Portals||stage==Stage::Cinematic||stage==Stage::EnterGame||stage==Stage::GoHome){
            lampHide=0.0f;
            lampGlow=0.32f+0.10f*std::sin(time*2.0f);
            if(!markerAnchored){ lampPos.y=FALLBACK_PORTAL_LAMP_Y; lampScale=FALLBACK_PORTAL_LAMP_SCALE; }
            else { lampPos=glm::vec3(0.0f); lampScale=1.0f; }
        }
        if(stage==Stage::Portals){
            int picked=portals.update(dt,handStates.data(),2,aspect,time,particles);
            for(int k=0;k<PortalManager::COUNT;++k)
                if(keyEdge(GLFW_KEY_1+k)&&portals.ready()){ portals.forceSelect(k); if(portals.selected()==k) picked=k; }
            // ---- Portal clips: hover plays the portal's own clip --------------
            const int hov=portals.ready()&&portals.selected()<0&&picked<0?portals.hovered():-1;
            if(hov!=clipHover.portal){
                if(clipHover.started){
                    audio.stopExclusive(0.12f);
                    if(!audio.exclusiveFinished(clipHover.token))
                        std::cout<<"[portal audio] "<<portals.portal(clipHover.portal).title<<": hand left, clip stopped"
                                 <<(portals.portal(clipHover.portal).playable()?" and entry cancelled":"")<<"\n";
                }
                clipHover.reset();
                clipHover.portal=hov;
            }
            if(hov>=0){
                const Portal& hp=portals.portal(hov);
                if(clipHover.hoverFor==0.0f) audio.play(Cue::PortalHover,1.0f,std::pow(2.0f,PORTAL_HOVER_SEMITONES[hov]/12.0f));
                clipHover.hoverFor+=dt;
                if(!clipHover.started&&clipHover.hoverFor>=PORTAL_CLIP_DEBOUNCE){
                    clipHover.started=true;
                    clipHover.token=audio.playExclusive(portalClip(hov));
                    std::cout<<"[portal audio] "<<hp.title<<" ("<<(hp.playable()?"open":"locked")<<"): "
                             <<(clipHover.token?std::string("playing ")+cueInfo(portalClip(hov)).name
                                                :std::string("no clip, plain dwell"))<<"\n";
                }
                if(clipHover.started&&hp.playable()){
                    float progress=0.0f; bool done=false;
                    if(clipHover.token){
                        const float length=std::max(audio.duration(portalClip(hov)),0.1f);
                        progress=std::min(1.0f,audio.exclusiveElapsed(clipHover.token)/length);
                        done=audio.exclusiveFinished(clipHover.token);
                    }else{
                        clipHover.fallback+=dt;
                        progress=clipHover.fallback/PortalManager::DWELL_SECONDS;
                        done=progress>=1.0f;
                    }
                    portals.setProgress(hov,progress);
                    if(done&&portals.confirm(hov,aspect,particles)){
                        picked=hov;
                        std::cout<<"[portal audio] "<<hp.title<<": clip finished, entering\n";
                    }
                }
                // ENTER (or the autoplay bot) enters the hovered portal now and skips its clip.
                const bool enterKey=keyEdge(GLFW_KEY_ENTER)||std::exchange(bot.pressEnter,false);
                if(enterKey&&picked<0){
                    if(hp.playable()&&portals.confirm(hov,aspect,particles)){
                        audio.stopExclusive(0.08f);
                        picked=hov;
                        std::cout<<"[portal audio] "<<hp.title<<": ENTER, clip skipped, entering\n";
                    }else if(!hp.playable()) audio.play(hp.state==PortalState::ComingSoon?Cue::PortalComingSoon:Cue::PortalLocked);
                }
            }else{ keyEdge(GLFW_KEY_ENTER); bot.pressEnter=false; }
            // Both first wishes done: THE FINAL TREAT breaks its seal, once.
            if(progress.rich&&progress.cutie&&!progress.unlockShown&&portals.ready()&&stageTime>0.5f&&portals.selected()<0){
                portals.startUnlock(PortalId::FinalTreat);
                progress.unlockShown=true; saveProgress(progressPath,progress);
                std::cout<<"[progress] both wishes completed: unlocking THE FINAL TREAT\n";
            }
            if(pendingCompleteSound&&stageTime>0.9f){ pendingCompleteSound=false; audio.play(Cue::GameComplete); }
            if(secondsSince(stageStart)<0.5f) portalMusicLogged=false;
            else if(!portalMusicLogged){
                portalMusicLogged=true;
                std::cout<<"[audio] portal screen: "<<cueInfo(audio.music()==Cue::None?Cue::MusicPortalWorld:audio.music()).name
                         <<(audio.musicProtected()?" (protected, still playing)":"")<<" at "<<audio.musicPosition()<<" s\n";
            }
            if(picked>=0){
                enteringPortal=picked;
                std::cout<<"Portal chosen: "<<portals.portal(picked).title<<"\n";
                enterStage(Stage::Cinematic,now,aspect);
            }
        }else if(stage==Stage::Cinematic){
            portals.update(dt,handStates.data(),0,aspect,time,particles);   // others fade out; no hands
            if(stageTime>=CINEMATIC_SECONDS) enterStage(Stage::EnterGame,now,aspect);
        }else if(stage==Stage::EnterGame){
            portals.update(dt,handStates.data(),0,aspect,time,particles);
            if(secondsSince(stageStart)>=PortalManager::ZOOM_SECONDS)
                enterStage(enteringPortal==0?Stage::RichRich:enteringPortal==1?Stage::CutiePatpoti:Stage::FinalTreat,now,aspect);
        }

        const bool inGame=stage==Stage::RichRich||stage==Stage::CutiePatpoti||stage==Stage::FinalTreat;
        if(stage==Stage::RichRich){
            rich.update(dt,handStates.data(),2,aspect,time,particles);
            if(snapped||keyEdge(GLFW_KEY_ENTER)) rich.onSnap();
        }else if(stage==Stage::CutiePatpoti){
            cutie.update(dt,handStates.data(),2,aspect,time,particles);
            if(snapped||keyEdge(GLFW_KEY_ENTER)) cutie.onSnap();
        }else if(stage==Stage::FinalTreat){
            treat.update(dt,handStates.data(),2,aspect,time,particles);
            if(snapped||keyEdge(GLFW_KEY_ENTER)) treat.onSnap();
        }
        // Everything the portals and games reported this frame -> sounds and progress.
        for(EventQueue* q:{&portals.events(),&rich.events(),&cutie.events(),&treat.events()}){
            for(GameEvent e:*q) onEvent(e);
            q->clear();
        }
        if(finaleTimer>=0.0f){
            finaleTimer-=dt;
            if(finaleTimer<0.0f&&stage==Stage::FinalTreat) enterStage(Stage::Ending,now,aspect);
        }
        // ---- The ending -------------------------------------------------------
        if(stage==Stage::Ending){
            // Its own clock: on the frame the ending begins, stageTime still holds the
            // previous stage's time (that fired the stamp and confetti on frame 0).
            const float endingTime=secondsSince(stageStart);
            endingClock=endingTime;
            if(!endingConfetti&&endingTime>=0.4f){ endingConfetti=true; audio.play(Cue::Confetti); }
            if(!endingStamped&&endingTime>=ENDING_STAMP_AT){
                endingStamped=true; audio.play(Cue::CertificateStamp);
                const glm::vec2 at(0.5f+150.0f*float(fbH)/720.0f/float(std::max(fbW,1)),0.43f+78.0f/720.0f);   // the stamp
                for(int k=0;k<60;++k){
                    Particle* p=particles.emit(); if(!p) break;
                    const float a=particles.random01()*6.2831853f, sp=0.15f+particles.random01()*0.5f;
                    p->pos=at; p->vel={std::cos(a)*sp/aspect,std::sin(a)*sp}; p->drag=2.5f;
                    p->life=0.5f+particles.random01()*0.5f; p->size=0.008f+particles.random01()*0.014f;
                    p->kind=k%2?ParticleKind::Spark:ParticleKind::Glow; p->color={1.0f,0.75f,0.35f,1.0f}; p->fadeIn=0.02f;
                }
            }
            sparkCarry+=dt*(endingTime<7.0f?30.0f:10.0f);
            while(sparkCarry>=1.0f){   // gold confetti and a few hearts drifting down
                sparkCarry-=1.0f;
                Particle* p=particles.emit(); if(!p) break;
                p->pos={particles.random01(),-0.03f};
                p->vel={(particles.random01()-0.5f)*0.08f,0.10f+particles.random01()*0.12f};
                p->turbulence=0.06f; p->life=4.0f+particles.random01()*2.0f;
                p->size=0.006f+particles.random01()*0.010f; p->spin=(particles.random01()-0.5f)*3.0f;
                const float r=particles.random01();
                p->kind=r<0.15f?ParticleKind::Heart:r<0.6f?ParticleKind::Spark:ParticleKind::Mote;
                if(p->kind==ParticleKind::Heart) p->size*=1.8f;
                p->color=r<0.15f?glm::vec4(1.0f,0.45f,0.65f,0.9f):glm::vec4(1.0f,0.80f+0.15f*particles.random01(),0.40f,0.9f);
                p->fadeIn=0.05f;
            }
            const bool enabled=endingTime>=ENDING_BUTTONS_AT;
            const bool toPortals=endPortals.update(dt,handStates.data(),2,aspect,enabled)||(enabled&&keyEdge(GLFW_KEY_H));
            const bool restart=endRestart.update(dt,handStates.data(),2,aspect,enabled)||(enabled&&keyEdge(GLFW_KEY_R));
            if(enabled&&endPortals.hovered&&!endPortalsHover) audio.play(Cue::UiHover);
            if(enabled&&endRestart.hovered&&!endRestartHover) audio.play(Cue::UiHover);
            endPortalsHover=endPortals.hovered; endRestartHover=endRestart.hovered;
            if(toPortals||restart){
                audio.play(Cue::UiConfirm); audio.play(Cue::GameExit);
                if(restart){
                    // Restarting is the player's explicit choice: the ending song fades
                    // out (the opening screen listens for a snap on the microphone).
                    audio.releaseProtected(Cue::None,2.0f);
                    progress=Progress{}; saveProgress(progressPath,progress); applyProgress();
                    std::cout<<"[ending] restart: the story begins again\n";
                }else std::cout<<"[ending] back to the portals\n";
                homeFrom=Stage::Ending; restartAfterHome=restart;
                enterStage(Stage::GoHome,now,aspect);
            }
        }
        // ---- Swipe up: back to the portals from either game ----------------
        float swipeProgress=0.0f;
        if(inGame){
            bool swiped=keyEdge(GLFW_KEY_H);
            // While the final treat's victory plays, the ending is about to start.
            const bool finaleComing=stage==Stage::FinalTreat&&treat.phase()==FinalTreatGame::Phase::Complete;
            for(int i=0;i<2;++i){
                const HandState& hs=handStates[i];
                const bool busy=stage==Stage::RichRich?rich.blocksSwipe(i):
                                stage==Stage::CutiePatpoti?cutie.blocksSwipe(i):treat.blocksSwipe(i);
                const bool eligible=hs.present&&!hs.pinching&&gameIntroOver;
                if(swipes[i].update(std::chrono::duration<double>(now-appStart).count(),hs.present,hs.palm,eligible,aspect,swipeParams)){
                    if(busy||finaleComing){
                        if(!finaleComing){ audio.play(Cue::UiInvalid); invalidAt=now; }
                        std::cout<<"[gesture] swipe up ignored (hand "<<i+1<<(busy?" is holding money":" - the ending is coming")<<")\n";
                    }else{ swiped=true; std::cout<<"[gesture] swipe up (hand "<<i+1<<")\n"; }
                }
                if(!busy) swipeProgress=std::max(swipeProgress,swipes[i].progress());
            }
            if(finaleComing) swiped=false;
            if(swiped){
                audio.play(Cue::SwipeHome); audio.play(Cue::GameExit);
                homeFrom=stage; restartAfterHome=false; enterStage(Stage::GoHome,now,aspect);
            }
        }
        if(stage==Stage::GoHome&&secondsSince(stageStart)>=GO_HOME_COVER_SECONDS){
            particles.clear();
            homeRevealStart=now;
            if(restartAfterHome){
                restartAfterHome=false;
                enterStage(Stage::WaitSnap,now,aspect);
            }else{
                portals.begin(lampUv,aspect,true);
                audio.play(Cue::ReturnPortals);
                if(returnWithCompletion){ returnWithCompletion=false; pendingCompleteSound=true; }
                enterStage(Stage::Portals,now,aspect);
            }
        }
        // ---- Music: one track per scene; asking again never restarts it -----
        {
            const Stage musicStage=stage==Stage::GoHome?(restartAfterHome?Stage::WaitSnap:Stage::Portals):stage;
            Cue want=Cue::None;
            switch(musicStage){
                // The portal world keeps its track through the clip, the cinematic and
                // the zoom; each game's own track starts when the game itself begins.
                case Stage::Awaken: case Stage::Portals: case Stage::Cinematic: case Stage::EnterGame:
                    want=Cue::MusicPortalWorld; break;
                case Stage::RichRich: want=Cue::MusicRich; break;
                case Stage::CutiePatpoti: want=Cue::MusicCutie; break;
                case Stage::FinalTreat: want=Cue::MusicFinalTreat; break;
                case Stage::Ending: want=Cue::MusicEnding; break;
                default: want=Cue::None; break;
            }
            // The ending song is protected: later requests wait until it ends.
            if(want==Cue::MusicEnding) audio.setMusic(want,2.5f,true);
            else audio.setMusic(want,1.4f);
            const float dim=stage==Stage::Cinematic?0.45f:1.0f;
            if(dim!=dimSent){ dimSent=dim; audio.setMusicDim(dim,0.6f); }
            // The lamp hums softly while it is on screen; rubbing / resting a hand on it adds friction.
            const bool wantHum=(stage==Stage::Summon&&materializePlayed)||stage==Stage::WaitTouch||stage==Stage::Awaken||
                               stage==Stage::Portals;
            if(wantHum!=lampHumOn){
                lampHumOn=wantHum;
                if(lampHumOn) audio.startLoop(Cue::LampHum,1.5f); else audio.stopLoop(Cue::LampHum,0.8f);
            }
            const bool wantRub=stage==Stage::WaitTouch&&lampTouched;
            if(wantRub!=lampRubOn){
                lampRubOn=wantRub;
                if(lampRubOn) audio.startLoop(Cue::LampRub,0.12f); else audio.stopLoop(Cue::LampRub,0.25f);
            }
            const bool wantAmbience=stage==Stage::CutiePatpoti||(stage==Stage::GoHome&&homeFrom==Stage::CutiePatpoti);
            if(wantAmbience!=ambienceOn){
                ambienceOn=wantAmbience;
                if(ambienceOn) audio.startLoop(Cue::CutieAmbience,2.0f); else audio.stopLoop(Cue::CutieAmbience,0.8f);
            }
            audio.update(dt);
        }
        particles.update(dt,aspect,time);

        // ---- Lamp shadow pass ----------------------------------------------
        const bool lampVisible=stage==Stage::Summon||stage==Stage::WaitTouch||stage==Stage::Awaken||stage==Stage::Portals||
                               stage==Stage::Cinematic||stage==Stage::EnterGame;
        glm::mat4 model(1.0f), lightVP(1.0f);
        glm::vec3 lampCenter(0.0f); float lampRadius=0.5f, shadowWorldTexel=0.002f;
        if(lampVisible){
            if(turntableOn) turntableAngle+=dt*0.6f;
            model=buildLampModel();
            lampCenter=glm::vec3(model*glm::vec4(modelCenter,1.0f));
            lampRadius=0.5f*glm::length(modelHi-modelLo)*lampWorldScale();
            if(markerAnchored){
                floorY=lampPos.y; // the marker plane is the real-world ground plane
                floorInit=true;
            }else{
                float minY=1e9f;
                for(int c=0;c<8;++c){
                    const glm::vec3 corner((c&1)?modelHi.x:modelLo.x,(c&2)?modelHi.y:modelLo.y,(c&4)?modelHi.z:modelLo.z);
                    minY=std::min(minY,(model*glm::vec4(corner,1.0f)).y);
                }
                if(!floorInit){ floorY=minY; floorInit=true; }
                floorY+=((minY-0.004f)-floorY)*std::min(1.0f,dt*10.0f);
            }
            const float ext=std::max(lampRadius*3.2f,0.01f);
            const float lightDistance=std::max(lampRadius*6.0f,0.06f);
            const float nearPlane=std::max(lampRadius*0.1f,0.001f);
            const float farPlane=std::max(lampRadius*12.0f,nearPlane+0.02f);
            const glm::mat4 lightView=glm::lookAt(lampCenter+KEY_DIR*lightDistance,lampCenter,glm::vec3(0,1,0));
            lightVP=glm::ortho(-ext,ext,-ext,ext,nearPlane,farPlane)*lightView;
            shadowWorldTexel=2.0f*ext/float(SHADOW_SIZE);
            if(shadowsEnabled&&lampHide<0.98f){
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
        glDepthMask(GL_TRUE);
        glClearColor(.02f,.015f,.03f,1); glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);

        const bool occlusionFresh=handMaskReady && std::chrono::duration<float>(now-occlusionReceived).count()<0.25f;
        const int64_t netNow=networkNowMs();
        const auto recent=[&](const std::atomic<int64_t>& stamp,int64_t ageMs){
            const int64_t seen=stamp.load(); return seen>0 && netNow-seen<ageMs;
        };
        const bool cameraConnected=recent(lastCameraDataMs,1500);
        const bool handsConnected=recent(lastHandDataMs,1500)||bot.enabled;
        const bool maskConnected=recent(lastOcclusionDataMs,2000);

        auto drawCamera=[&](){
            if(cameraReady){
                glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glUseProgram(bgProgram);
                glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,bgTexture);
                glUniform1i(glGetUniformLocation(bgProgram,"frameTex"),0);
                glBindVertexArray(bgVao); glDrawArrays(GL_TRIANGLES,0,6);
            }else{
                ui.begin(fbW,fbH,time);
                ui.veil(glm::vec4(0.07f,0.05f,0.12f,1.0f),glm::vec4(0.015f,0.01f,0.03f,1.0f));
            }
        };
        auto drawHands=[&](glm::vec3 glow,float glowStrength){
            for(int i=0;i<2;++i){
                if(lastHandSeenAt[i].time_since_epoch().count()==0) continue;
                const float lost=secondsSince(lastHandSeenAt[i]);
                drawGlowHand(lastHandLandmarks[i],aspect,time,glowStrength*std::clamp(1.0f-(lost-.15f)/.4f,0.0f,1.0f),glow);
            }
            if(cameraReady&&handMaskReady){
                const float age=secondsSince(occlusionReceived);
                if(age<.7f) drawHandCutout(maskW,maskH,glow,std::clamp(1.0f-(age-.25f)/.45f,0.0f,1.0f));
            }
        };
        auto drawLamp=[&](){
            if(!lampVisible||lampHide>=0.999f) return;
            glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDisable(GL_BLEND);
            glActiveTexture(GL_TEXTURE8); glBindTexture(GL_TEXTURE_2D,shadowTex);
            if(shadowsEnabled&&groundShadow&&lampHide<0.3f){
                glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
                glUseProgram(floorProgram.id);
                const glm::mat4 viewProj=projection*view;
                glUniformMatrix4fv(floorProgram("viewProj"),1,GL_FALSE,glm::value_ptr(viewProj));
                glUniformMatrix4fv(floorProgram("lightVP"),1,GL_FALSE,glm::value_ptr(lightVP));
                glUniform3f(floorProgram("center"),lampCenter.x,floorY,lampCenter.z);
                glUniform1f(floorProgram("halfSize"),lampRadius*4.0f);
                glUniform1f(floorProgram("radius"),lampRadius);
                glUniform1f(floorProgram("strength"),0.55f*(1.0f-lampHide));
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
            // Warm key and a stronger rim for crisper gold highlights.
            glUniform3f(modelProgram("keyColor"),3.6f,3.1f,2.5f);
            glUniform3f(modelProgram("fillColor"),0.75f,0.95f,1.35f);
            glUniform3f(modelProgram("rimColor"),2.4f,2.1f,1.7f);
            glUniform1i(modelProgram("shadowsOn"),shadowsEnabled?1:0);
            glUniform3fv(modelProgram("envTint"),1,glm::value_ptr(camTint));
            glUniform1f(modelProgram("envIntensity"),camGain);
            glUniform1f(modelProgram("exposure"),exposure);
            glUniform1f(modelProgram("prefilterMaxLod"),float(PREF_LEVELS-1));
            glUniform1f(modelProgram("shadowTexel"),1.0f/float(SHADOW_SIZE));
            glUniform1f(modelProgram("shadowWorldTexel"),shadowWorldTexel);
            glUniform1f(modelProgram("hideAmount"),lampHide);
            glUniform1f(modelProgram("glowAmount"),lampGlow);
            glUniform1f(modelProgram("effectTime"),time);
            glUniform1f(modelProgram("dissolveScale"),0.45f);
            glUniform3fv(modelProgram("glowColor"),1,glm::value_ptr(LAMP_GLOW_COLOR));
            const char* samplers[]={"baseColorMap","metallicRoughnessMap","normalMap","occlusionMap","emissiveMap",
                                    "irradianceMap","prefilterMap","brdfLUT","shadowMap"};
            for(int i=0;i<9;++i) glUniform1i(modelProgram(samplers[i]),i);
            glActiveTexture(GL_TEXTURE5); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.irradiance);
            glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_CUBE_MAP,ibl.prefilter);
            glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_2D,ibl.brdf);
            auto bindTex=[](int unit,GLuint tex){ glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,tex); };
            auto drawMeshes=[&](bool blendPass){
                for(const Mesh& mesh:meshes){
                    if((mesh.alphaMode==2)!=blendPass) continue;
                    glBindVertexArray(mesh.vao);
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
                    glDrawArrays(GL_TRIANGLES,0,mesh.count);
                }
            };
            drawMeshes(false);
            glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA); glDepthMask(GL_FALSE);
            drawMeshes(true);
            glDepthMask(GL_TRUE); glDisable(GL_BLEND);
            glActiveTexture(GL_TEXTURE0);

            // The real hand in front of the lamp hides it (depth-tested mask).
            if(cameraReady && occlusionFresh && fbW>0 && fbH>0){
                if(!handOcclusionDepthFbo) glGenFramebuffers(1,&handOcclusionDepthFbo);
                if(handDepthW!=static_cast<GLuint>(fbW) || handDepthH!=static_cast<GLuint>(fbH)){
                    glBindTexture(GL_TEXTURE_2D,virtualDepthTexture);
                    glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT32F,fbW,fbH,0,GL_DEPTH_COMPONENT,GL_FLOAT,nullptr);
                    glBindFramebuffer(GL_FRAMEBUFFER,handOcclusionDepthFbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,virtualDepthTexture,0);
                    glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
                    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
                        std::cerr<<"Hand occlusion depth framebuffer incomplete\n";
                    glBindFramebuffer(GL_FRAMEBUFFER,0);
                    handDepthW=static_cast<GLuint>(fbW); handDepthH=static_cast<GLuint>(fbH);
                }
                glBindFramebuffer(GL_FRAMEBUFFER,handOcclusionDepthFbo);
                glViewport(0,0,fbW,fbH); glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
                glClearDepth(1.0); glClear(GL_DEPTH_BUFFER_BIT);
                glUseProgram(occlusionDepthProgram);
                glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"model"),1,GL_FALSE,glm::value_ptr(model));
                glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"view"),1,GL_FALSE,glm::value_ptr(view));
                glUniformMatrix4fv(glGetUniformLocation(occlusionDepthProgram,"projection"),1,GL_FALSE,glm::value_ptr(projection));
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
                glDepthMask(GL_TRUE); glActiveTexture(GL_TEXTURE0);
            }
        };

        const Stage sceneStage=stage==Stage::GoHome?homeFrom:stage;
        if(sceneStage==Stage::RichRich){
            // The mall world, with your hand cut out of the camera and drawn into it.
            drawWishWorld(time,stageTime+(stage==Stage::GoHome?2.0f:0.0f),fbW,fbH);
            ui.begin(fbW,fbH,time);
            rich.renderBack(ui,aspect,time);
            drawHands(glm::vec3(1.0f,0.80f,0.40f),0.8f);
            ui.begin(fbW,fbH,time);
            rich.renderFront(ui,handStates.data(),2,aspect,time);
            particles.render(0,aspect,time); particles.render(1,aspect,time);
            ui.begin(fbW,fbH,time);
            if(stage==Stage::RichRich) drawSwipeHint(ui,swipeProgress,time,std::clamp((stageTime-SCENE_INTRO_SECONDS)/0.5f,0.0f,1.0f));
        }else if(sceneStage==Stage::CutiePatpoti){
            drawCamera();
            ui.begin(fbW,fbH,time);
            cutie.renderBackdrop(ui,aspect,time);
            cutie.renderBack(ui,aspect,time);
            drawHands(glm::vec3(1.0f,0.55f,0.75f),0.35f);
            ui.begin(fbW,fbH,time);
            cutie.renderFront(ui,handStates.data(),2,aspect,time);
            particles.render(0,aspect,time); particles.render(1,aspect,time);
            ui.begin(fbW,fbH,time);
            if(stage==Stage::CutiePatpoti) drawSwipeHint(ui,swipeProgress,time,std::clamp((stageTime-SCENE_INTRO_SECONDS)/0.5f,0.0f,1.0f));
        }else if(sceneStage==Stage::Ending){
            drawCamera();
            ui.begin(fbW,fbH,time);
            drawEnding(ui,endingClock,time,endPortals,endRestart);
            particles.render(0,aspect,time); particles.render(1,aspect,time);
        }else if(sceneStage==Stage::FinalTreat){
            drawCamera();
            ui.begin(fbW,fbH,time);
            treat.renderBackdrop(ui,aspect,time);
            treat.renderBack(ui,aspect,time);
            drawHands(glm::vec3(0.80f,0.50f,1.0f),0.35f);
            ui.begin(fbW,fbH,time);
            treat.renderFront(ui,handStates.data(),2,aspect,time);
            particles.render(0,aspect,time); particles.render(1,aspect,time);
            ui.begin(fbW,fbH,time);
            if(stage==Stage::FinalTreat) drawSwipeHint(ui,swipeProgress,time,std::clamp((stageTime-SCENE_INTRO_SECONDS)/0.5f,0.0f,1.0f));
        }else{
            drawCamera();
            ui.begin(fbW,fbH,time);
            if(lampVisible&&lampGlow>0.01f)   // warm light pool behind the lamp
                ui.glow(lampScreenPx,lampRadiusPx*(2.6f+lampGlow),glm::vec4(LAMP_GLOW_COLOR,std::min(0.65f,0.45f*lampGlow)));
            particles.render(0,aspect,time);
            drawLamp();
            particles.render(1,aspect,time);
            ui.begin(fbW,fbH,time);
            if(stage==Stage::Awaken&&awakenPulseDone){
                const float t=secondsSince(pulseAt);
                if(t<0.9f){
                    const float a=1.0f-t/0.9f;
                    ui.ring(lampScreenPx,lampRadiusPx*(1.0f+t*9.0f),(10.0f*a+2.0f)*ui.scale(),glm::vec4(1.0f,0.85f,0.5f,a),
                            24.0f*ui.scale());
                    ui.ring(lampScreenPx,lampRadiusPx*(0.8f+t*5.5f),3.0f*ui.scale(),glm::vec4(1.0f,0.95f,0.8f,a*0.8f),10.0f*ui.scale());
                    ui.veil(glm::vec4(1.0f*0.35f*a*a,0.8f*0.35f*a*a,0.45f*0.35f*a*a,0.0f),glm::vec4(0.0f));
                }
            }
            if(stage==Stage::Portals) portals.render(ui,aspect,time);
            if(stage==Stage::Cinematic||stage==Stage::EnterGame){
                // Pause: the world dims, the chosen portal moves to the centre, captions.
                const float k=stage==Stage::Cinematic?smooth01(0.0f,0.6f,stageTime):1.0f;
                ui.veil(glm::vec4(0.02f,0.01f,0.04f,0.62f)*k,glm::vec4(0.01f,0.0f,0.02f,0.70f)*k);
            }
            if(stage==Stage::Cinematic){
                portals.renderFocus(ui,time,stageTime,smooth01(0.15f,1.2f,stageTime));
                drawCinematic(ui,stageTime,CINEMATIC_SECONDS,portals.portal(enteringPortal),enteringPortal,time);
            }
            if(stage==Stage::EnterGame) portals.renderZoom(ui,aspect,time,secondsSince(stageStart));
            if(stage==Stage::Portals)   // hand cursors
                for(int i=0;i<2;++i){
                    if(!handStates[i].present) continue;
                    const glm::vec2 c=ui.uvToPx(handStates[i].indexTip);
                    const int hov=portals.hovered();
                    const glm::vec3 col=hov>=0?portals.portal(hov).rim:glm::vec3(0.75f,0.9f,1.0f);
                    ui.glow(c,26.0f*ui.scale(),glm::vec4(col,0.6f));
                    ui.ring(c,11.0f*ui.scale(),2.5f*ui.scale(),glm::vec4(col,0.9f),6.0f*ui.scale());
                    ui.disc(c,3.5f*ui.scale(),glm::vec4(1.0f),glm::vec4(1.0f));
                }
            if(stage==Stage::WaitTouch){
                const float a=std::clamp((stageTime-0.8f)/0.6f,0.0f,1.0f);
                const float s=ui.scale();
                const float breathe=0.5f+0.5f*std::sin(time*2.5f);
                // A faint dashed ring marks the lamp; it fills as the touch charges.
                for(int k=0;k<12;++k)
                    ui.ring(lampScreenPx,lampRadiusPx*1.15f,2.0f*s,glm::vec4(1.0f,0.85f,0.55f,(0.18f+0.12f*breathe)*a*(1.0f-touchCharge)),
                            0.0f,float(k)/12.0f+time*0.03f,0.045f);
                if(touchCharge>0.0f)
                    ui.ring(lampScreenPx,lampRadiusPx*1.15f,4.0f*s,glm::vec4(1.0f,0.85f,0.45f,0.95f),12.0f*s,0.0f,touchCharge);
                drawPromptPill(ui,"Touch the lamp to wake it",time,a*(1.0f-0.6f*touchCharge));
            }
            if(stage==Stage::WaitTouch)   // fingertip cursors, so you can see where you are touching
                for(int i=0;i<2;++i){
                    if(!handStates[i].present) continue;
                    const glm::vec2 c=ui.uvToPx(handStates[i].indexTip);
                    ui.glow(c,22.0f*ui.scale(),glm::vec4(1.0f,0.8f,0.45f,0.5f));
                    ui.ring(c,9.0f*ui.scale(),2.0f*ui.scale(),glm::vec4(1.0f,0.88f,0.6f,0.9f),5.0f*ui.scale());
                }
            if(stage==Stage::WaitSnap){
                TextStyle t; t.color=glm::vec4(1.0f,0.92f,0.7f,0.85f); t.glow=glm::vec4(1.0f,0.7f,0.3f,0.4f);
                t.glowWidth=8.0f*ui.scale(); t.tracking=0.08f;
                ui.text(Font::Title,"THE WISH GONE WRONG",ui.size()*glm::vec2(0.5f,0.10f),30.0f*ui.scale(),Align::Center,t);
                drawPromptPill(ui,"Snap your fingers to summon the lamp",time,std::clamp(stageTime/0.8f,0.0f,1.0f));
            }
        }
        // Transitions on top of everything.
        ui.begin(fbW,fbH,time);
        if(inGame){
            const PortalId id=stage==Stage::RichRich?PortalId::RichRich:
                              stage==Stage::CutiePatpoti?PortalId::CutiePatpoti:PortalId::FinalTreat;
            if(secondsSince(invalidAt)<1.6f)
                drawPromptPill(ui,"Let go of the money first, then swipe up",time,std::clamp((1.6f-secondsSince(invalidAt))/0.3f,0.0f,1.0f));
            drawSceneIntro(stageTime,aspect,portals.portal(int(id)).rim);
        }
        if(stage==Stage::GoHome){
            const float t=std::clamp(secondsSince(stageStart)/GO_HOME_COVER_SECONDS,0.0f,1.0f);
            drawTransitionVeil(0.0f,1.1f*(1.0f-(1.0f-t)*(1.0f-t)),time,aspect,
                               homeFrom==Stage::Ending?glm::vec3(1.0f,0.8f,0.45f):glm::vec3(0.55f,0.7f,1.0f));
        }else if(homeRevealStart.time_since_epoch().count()!=0&&secondsSince(homeRevealStart)<GO_HOME_REVEAL_SECONDS){
            const float t=secondsSince(homeRevealStart)/GO_HOME_REVEAL_SECONDS;
            drawTransitionVeil(1.1f*t*t,1.1f,time,aspect,glm::vec3(0.55f,0.7f,1.0f));
        }
        ui.begin(fbW,fbH,time);
        drawStatusDots(ui,cameraConnected,handsConnected,maskConnected,inGame?0.5f:0.85f);

        if(handDebugMode){
            ui.begin(fbW,fbH,time);
            if(markerRegionActive) for(const auto& corner:smoothedMarkerCorners)
                ui.disc(ui.uvToPx(corner),5.0f,glm::vec4(.15f,.9f,.65f,.9f),glm::vec4(.15f,.9f,.65f,.9f));
            for(int i=0;i<2;++i) if(h[i].present){
                for(const auto& l:h[i].landmarks)
                    ui.disc(ui.uvToPx(glm::vec2(l)),3.0f,glm::vec4(.25f,.92f,.56f,.9f),glm::vec4(.25f,.92f,.56f,.9f));
                const glm::vec2 tip(h[i].indexTipX,h[i].indexTipY);
                const bool onMarker=markerRegionActive&&pointInMarkerQuad(tip,smoothedMarkerCorners);
                ui.ring(ui.uvToPx(tip),9.0f,3.0f,onMarker?glm::vec4(1.0f,.78f,.12f,1.0f):glm::vec4(.1f,.85f,1.0f,.9f));
                const HandState& hs=handStates[i];
                char buf[128];
                std::snprintf(buf,sizeof(buf),"hand %d  fingers %d  pinch %.2f%s%s%s",i+1,hs.extendedFingers,hs.pinchRatio,
                              hs.pinching?"  PINCH":"",hs.open?"  OPEN":"",hs.fist?"  FIST":"");
                TextStyle t; t.color=glm::vec4(0.6f,1.0f,0.8f,1.0f);
                ui.text(Font::Bold,buf,ui.uvToPx(hs.palm)+glm::vec2(0.0f,60.0f),13.0f,Align::Center,t);
            }
        }

        titleTimer-=dt;
        if(titleTimer<=0.0f){
            titleTimer=0.25f;
            std::string title="The Wish Gone Wrong | "+std::string(stageName(stage));
            if(stage==Stage::WaitSnap) title+=" (SPACE = test snap)";
            if(stage==Stage::WaitTouch) title+=" (ENTER = test touch)";
            if(stage==Stage::Portals) title+=" (1-8 = touch a portal, U = test unlock, F10 = reset progress)";
            if(stage==Stage::Ending) title+=" (H = portals, R = restart)";
            if(inGame) title+=" (ENTER = start/again, H = home)";
            title+=" | ";
            if(!anchoringEnabled) title+="anchor OFF";
            else if(!haveFilteredPose) title+="no marker: lamp floats in view";
            else if(markerVisible && arPose.source==2) title+="anchored via chessboard";
            else if(markerVisible && arPose.source==3) title+="pose held briefly";
            else if(markerVisible) title+="anchored";
            else title+="marker lost, holding pose";
            title+=" | PHONE VIDEO "+std::string(cameraConnected?"OK":"WAITING");
            title+=" | HANDS "+std::string(handsConnected?"OK":"WAITING");
            title+=" | MASK "+std::string(maskConnected?"OK":"WAITING");
            if(occlusionFresh) title+=" "+std::to_string(handMaskPixels)+"px";
            if(handDebugMode){
                title+=" | MIC "+(snapListener.available?std::to_string(snapListener.level.load()).substr(0,5):std::string("OFF"));
                title+=" | depth "+std::to_string(occlusionDepth0).substr(0,4)+"/"+std::to_string(occlusionDepth1).substr(0,4)+"m";
            }else title+=" | D: hand debug";
            title+=" | F5-F9 volume";
            glfwSetWindowTitle(window,title.c_str());
        }
        auto saveShot=[&](const std::string& path){
            cv::Mat shot(fbH,fbW,CV_8UC3);
            glPixelStorei(GL_PACK_ALIGNMENT,1);
            glReadBuffer(GL_BACK);
            glReadPixels(0,0,fbW,fbH,GL_BGR,GL_UNSIGNED_BYTE,shot.data);
            cv::flip(shot,shot,0);
            cv::imwrite(path,shot);
            std::cout<<"Saved screenshot "<<path<<" ("<<stageName(stage)<<", t="<<appTime<<")\n";
        };
        if(screenshotPath&&appTime>screenshotAfter){ saveShot(screenshotPath); glfwSetWindowShouldClose(window,1); }
        while(nextShot<shotTimes.size()&&appTime>=shotTimes[nextShot]){
            saveShot(shotPrefix+std::to_string(nextShot)+".png"); ++nextShot;
        }
        if(quitAfter>0.0f&&appTime>quitAfter) glfwSetWindowShouldClose(window,1);
        if(bot.enabled&&bot.finished&&autoplayQuit) glfwSetWindowShouldClose(window,1);
        if(const GLenum err=glGetError(); err!=GL_NO_ERROR){
            static int reported=0;
            if(reported++<5) std::cerr<<"OpenGL error 0x"<<std::hex<<err<<std::dec<<" during "<<stageName(stage)<<"\n";
        }

        glfwSwapBuffers(window);
    }
    if(frames>0) std::cout<<"[perf] "<<frames<<" frames, average "<<(frameTimeSum/frames*1000.0f)<<" ms, worst "
                          <<(worstFrame*1000.0f)<<" ms\n";

    running=false;
    for(const int fd:{cameraClientFd.load(),cameraListenFd.load(),handSocketFd.load(),markerSocketFd.load(),
                      occlusionClientFd.load(),occlusionListenFd.load(),discoverySocketFd.load()})
        if(fd>=0) shutdown(fd,SHUT_RDWR);
    if(cameraThread.joinable()) cameraThread.join();
    if(handThread.joinable()) handThread.join();
    if(markerThread.joinable()) markerThread.join();
    if(occlusionThread.joinable()) occlusionThread.join();
    if(discoveryThread.joinable()) discoveryThread.join();
    snapListener.stop();
    {
        std::cout<<"[audio] music starts:";
        for(Cue c:{Cue::MusicPortalWorld,Cue::MusicRich,Cue::MusicCutie,Cue::MusicFinalTreat,Cue::MusicEnding})
            std::cout<<" "<<cueInfo(c).name<<"="<<audio.musicStarts(c);
        std::cout<<"\n";
    }
    audio.shutdown();
    cutie.destroyGL();
    treat.destroyGL();
    rich.destroyGL();
    portals.destroyGL();
    particles.destroy();
    ui.destroy();
    for(const Model* m:{&lampModel,&mallModel})
        for(const Mesh& mesh:m->meshes){ glDeleteVertexArrays(1,&mesh.vao); glDeleteBuffers(1,&mesh.vbo); }
    for(GLuint program:{sceneBackdropProgram,sceneLightsProgram,handCutoutProgram,glowHandProgram,sceneIntroProgram,
                        transitionProgram,bgProgram,handOcclusionProgram,occlusionDepthProgram})
        glDeleteProgram(program);
    modelProgram.destroy(); depthProgram.destroy(); floorProgram.destroy();
    for(GLuint texture:ownedMaterialTextures) glDeleteTextures(1,&texture);
    glDeleteTextures(1,&ibl.env); glDeleteTextures(1,&ibl.irradiance);
    glDeleteTextures(1,&ibl.prefilter); glDeleteTextures(1,&ibl.brdf);
    glDeleteTextures(1,&shadowTex); glDeleteFramebuffers(1,&shadowFbo);
    glDeleteTextures(1,&bgTexture); glDeleteTextures(1,&handMaskTexture);
    glDeleteTextures(1,&virtualDepthTexture);
    if(handOcclusionDepthFbo) glDeleteFramebuffers(1,&handOcclusionDepthFbo);
    glDeleteVertexArrays(1,&bgVao); glDeleteBuffers(1,&bgVbo);
    glDeleteVertexArrays(1,&emptyVao);
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
