#include "portals.h"

#include "gfx.h"
#include "particles.h"
#include "ui.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>

namespace {
const char* portalVS = R"(
#version 460 core
layout(location=0) in vec2 corner;
uniform vec2 screen, center, extent;
out vec2 Local;
void main(){
    Local=corner*extent;
    vec2 p=center+Local;
    gl_Position=vec4(p.x/screen.x*2.0-1.0,1.0-p.y/screen.y*2.0,0.0,1.0);
}
)";

// One portal. Shared structure: outer halo, a glowing frame whose SHAPE
// depends on the portal, a living interior, dashed orbit rings. Identity:
//   0 coins      1 hearts      2 arcane seals   3 gym (hex frame, dumbbell, heartbeat)
//   4 toxic      5 vinyl + EQ  6 mandala        7 football
// locked = 1 desaturates and slows a sealed / coming-soon portal.
const char* portalFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform float radius, time, hover, flash, alpha, locked;
uniform int kind;
uniform vec3 rim, deep, accent;
const float TAU=6.28318530718, PI=3.14159265359;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
float hash1(float n){ return fract(sin(n)*43758.5453); }
float noise(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){ float v=0.0,a=0.5; for(int i=0;i<5;++i){ v+=a*noise(p); p=p*2.03+vec2(3.1,1.7); a*=0.5; } return v; }
float sdSeg(vec2 p,vec2 a,vec2 b){ vec2 pa=p-a,ba=b-a; return length(pa-ba*clamp(dot(pa,ba)/dot(ba,ba),0.0,1.0)); }
float sdBox(vec2 p,vec2 b){ vec2 d=abs(p)-b; return length(max(d,0.0))+min(max(d.x,d.y),0.0); }
float sdHeart(vec2 p){          // y up, unit size
    p.x=abs(p.x);
    if(p.y+p.x>1.0) return sqrt(dot(p-vec2(0.25,0.75),p-vec2(0.25,0.75)))-sqrt(2.0)/4.0;
    return sqrt(min(dot(p-vec2(0.0,1.0),p-vec2(0.0,1.0)),dot(p-0.5*max(p.x+p.y,0.0),p-0.5*max(p.x+p.y,0.0))))*sign(p.x-p.y);
}
float rune(int id,vec2 q){
    q.y=-q.y;
    float d=1e3;
    if(id==0){ d=min(sdSeg(q,vec2(-0.3,-1),vec2(-0.3,1)),min(sdSeg(q,vec2(-0.3,0.2),vec2(0.5,0.7)),sdSeg(q,vec2(-0.3,-0.3),vec2(0.5,0.2)))); }
    else if(id==1){ d=min(sdSeg(q,vec2(0,-1),vec2(0,1)),min(sdSeg(q,vec2(0,0.2),vec2(-0.6,0.9)),sdSeg(q,vec2(0,0.2),vec2(0.6,0.9)))); }
    else if(id==2){ d=min(sdSeg(q,vec2(0.4,0.9),vec2(-0.4,0.3)),min(sdSeg(q,vec2(-0.4,0.3),vec2(0.4,-0.3)),sdSeg(q,vec2(0.4,-0.3),vec2(-0.4,-0.9)))); }
    else if(id==3){ d=min(sdSeg(q,vec2(0,-1),vec2(0,1)),min(sdSeg(q,vec2(0,1),vec2(-0.6,0.4)),sdSeg(q,vec2(0,1),vec2(0.6,0.4)))); }
    else if(id==4){ d=min(sdSeg(q,vec2(0.4,0.8),vec2(-0.4,0.0)),sdSeg(q,vec2(-0.4,0.0),vec2(0.4,-0.8))); }
    else { d=min(sdSeg(q,vec2(-0.6,-0.9),vec2(0.6,0.9)),sdSeg(q,vec2(-0.6,0.9),vec2(0.6,-0.9))); }
    return d;
}
vec4 over(vec4 d,vec4 s){ return s+d*(1.0-s.a); }
// Frame radius as a function of angle: each portal has its own silhouette.
float frameRadius(float a,float t){
    vec2 dir=vec2(cos(a),sin(a));
    float base=1.0+(fbm(dir*2.2+vec2(t*0.7,-t*0.5))-0.5)*0.06*(1.0+hover);
    if(kind==1) base+=0.025*sin(a*8.0+t*1.5);                                   // soft wavy
    if(kind==3){ float s=mod(a+PI/6.0,PI/3.0)-PI/6.0; base=0.97*cos(PI/6.0)/cos(s); }   // hexagon
    if(kind==4){ float dn=max(sin(a),0.0);                                       // drips (down)
                 float drip=pow(noise(vec2(a*5.0,0.0)),3.0)*(0.5+0.5*sin(t*1.7+a*9.0));
                 base+=dn*drip*0.20+0.02*sin(a*14.0+t*3.0); }
    if(kind==5){ float bar=floor(a/TAU*56.0);                                     // equalizer
                 float lvl=noise(vec2(bar*1.7,t*7.0))*(0.6+0.4*sin(t*4.0+bar));
                 base+=step(0.35,fract(a/TAU*56.0))*lvl*0.16; }
    if(kind==6) base+=0.07*pow(abs(cos(a*6.0)),4.0);                             // lotus petals
    if(kind==7) base+=0.018*sin(a*20.0+t*0.8);                                   // stitched-ball rim
    return base;
}
void main(){
    vec2 p=Local/radius;
    float r=length(p), a=atan(p.y,p.x);
    float speed=mix(1.0,0.45,locked);
    float t=time*speed;
    float glowBoost=(1.0+hover*0.9)*mix(1.0,0.75,locked);
    float rimR=frameRadius(a,t);
    vec4 col=vec4(0.0);

    // Outer halo.
    float outside=max(r-rimR,0.0);
    col.rgb+=rim*exp(-outside*(6.5-hover*2.5))*step(rimR,r)*(0.50+0.55*hover)*mix(1.0,0.6,locked);

    // Interior.
    if(r<rimR+0.03){
        float lr=log(max(r,0.015));
        float sw=a+lr*-2.4+t*1.3;
        vec2 sp=vec2(cos(sw),sin(sw));
        float n=fbm(sp*1.8+vec2(lr*1.4-t*0.8,t*0.2));
        float arms=0.5+0.5*sin(sw*3.0+n*3.5);
        float depth=smoothstep(0.0,0.95,r/rimR);
        vec3 c=mix(deep*0.18,deep,depth);
        c=mix(c,rim,pow(arms,3.0)*0.55*depth*(0.5+0.9*n));
        c+=rim*pow(n,3.0)*0.55;
        c+=accent*exp(-r*r*12.0)*0.95;
        if(kind==0){                                                    // RICH: spinning coins + gold dust
            for(int i=0;i<7;i++){
                float fi=float(i);
                float ang=t*0.55+fi*TAU/7.0+0.25*sin(t*0.3+fi);
                float rr=0.30+0.30*fract(fi*0.618+t*0.04);
                vec2 cp=rr*vec2(cos(ang),sin(ang));
                float cr=0.075+0.025*sin(fi*3.0);
                float flip=abs(cos(t*2.2+fi*1.7));
                vec2 q=p-cp; q.x/=max(flip,0.18);
                float d=length(q)-cr;
                float coin=smoothstep(0.012,-0.012,d)*smoothstep(0.0,0.25,rr);
                vec3 cc=mix(vec3(0.95,0.68,0.18),vec3(1.0,0.95,0.62),0.5-0.5*q.y/cr)*(0.6+0.4*flip);
                cc+=vec3(1.0,0.9,0.6)*smoothstep(0.018,0.0,abs(d+0.02))*0.45;
                c=mix(c,cc,coin);
            }
            vec2 g=vec2(a/TAU*40.0,lr*6.0-t*1.5);
            float h=hash(floor(g));
            c+=vec3(1.0,0.85,0.4)*step(0.92,h)*smoothstep(0.35,0.0,length(fract(g)-0.5))*(0.5+0.5*sin(t*6.0+h*40.0));
        }else if(kind==1){                                              // CUTIE: hearts + dreamy bokeh
            for(int i=0;i<9;i++){
                float fi=float(i);
                vec2 bp=vec2(hash1(fi*3.1)-0.5,fract(hash1(fi*7.7)-t*0.06*(0.5+hash1(fi))) -0.5)*1.6;
                c+=accent*smoothstep(0.16,0.0,length(p-bp))*0.18;
            }
            for(int i=0;i<6;i++){
                float fi=float(i);
                float ang=t*0.45+fi*TAU/6.0;
                float rr=0.50+0.06*sin(t*1.3+fi);
                vec2 q=(p-rr*vec2(cos(ang),sin(ang)))/(0.15+0.02*sin(t*3.0+fi));
                q.y=-q.y+0.55;                                           // screen y is down
                float d=sdHeart(q);
                float heart=smoothstep(0.06,-0.04,d);
                vec3 hc=mix(vec3(1.0,0.35,0.58),vec3(1.0,0.75,0.85),smoothstep(0.6,-0.2,q.y));
                c=mix(c,hc,heart*0.95);
                c+=vec3(1.0,0.6,0.75)*exp(-max(d,0.0)*12.0)*0.25;
            }
            vec2 q=p/(0.26+0.03*sin(t*2.6)); q.y=-q.y+0.55;               // beating heart in the eye
            float d=sdHeart(q);
            c=mix(c,vec3(1.0,0.82,0.88),smoothstep(0.05,-0.05,d)*0.9);
            c+=vec3(1.0,0.5,0.7)*exp(-max(d,0.0)*8.0)*0.45;
        }else if(kind==2){                                              // FINAL TREAT: runes + hexagram
            float ringR=0.64;
            float ra=a+t*0.4;
            float seg=TAU/8.0;
            float idx=floor(ra/seg+0.5);
            vec2 q=vec2((ra-idx*seg)*ringR,r-ringR)/0.12;
            int rid=int(mod(idx,6.0));
            float glyph=smoothstep(0.17,0.06,rune(rid,q))*step(abs(q.x),1.2)*step(abs(q.y),1.4);
            c=mix(c,accent*1.35,glyph*0.9);
            c+=accent*smoothstep(0.012,0.0,abs(r-0.82))*0.5;
            c+=accent*smoothstep(0.010,0.0,abs(r-0.47))*0.4;
            float b=-t*0.3, tri=1e3;
            for(int k=0;k<6;k++){
                float a0=b+float(k)*TAU/3.0+(k>=3?TAU/6.0:0.0), a1=a0+TAU/3.0;
                tri=min(tri,sdSeg(p,0.45*vec2(cos(a0),sin(a0)),0.45*vec2(cos(a1),sin(a1))));
            }
            c+=accent*smoothstep(0.014,0.0,tri)*0.85;
        }else if(kind==3){                                              // SO WHAT?: gym
            c=mix(vec3(0.07,0.07,0.08),vec3(0.20,0.20,0.22),depth);
            float lines=step(0.9,fract(a/TAU*24.0+t*0.5))*smoothstep(0.2,0.9,r);
            c+=rim*lines*0.25;
            float ang=t*0.8; vec2 q=mat2(cos(ang),-sin(ang),sin(ang),cos(ang))*p;
            float bell=min(sdBox(q,vec2(0.42,0.035)),min(sdBox(q-vec2(0.36,0.0),vec2(0.06,0.22)),sdBox(q+vec2(0.36,0.0),vec2(0.06,0.22))));
            bell=min(bell,min(sdBox(q-vec2(0.27,0.0),vec2(0.04,0.16)),sdBox(q+vec2(0.27,0.0),vec2(0.04,0.16))));
            c=mix(c,vec3(0.75,0.78,0.82)*(0.8+0.4*smoothstep(0.2,-0.2,q.y)),smoothstep(0.012,-0.012,bell));
            float x=p.x, ph=fract(x*0.6-t*0.6);                           // heartbeat line
            float ecg=0.62+(ph>0.45&&ph<0.5?-(ph-0.45)*6.0:ph>=0.5&&ph<0.55?-(0.55-ph)*6.0:0.0)+(ph>0.55&&ph<0.6?(ph-0.55)*2.0:ph>=0.6&&ph<0.65?(0.65-ph)*2.0:0.0);
            c+=accent*smoothstep(0.03,0.0,abs(p.y-ecg))*step(abs(x),0.8)*1.2;
        }else if(kind==4){                                              // TOXIC MASCULINITY: acid
            vec3 acid=vec3(0.45,1.0,0.25);
            c=mix(vec3(0.10,0.03,0.14),vec3(0.18,0.35,0.06),n*depth);
            c+=acid*pow(arms,4.0)*0.45*depth;
            for(int i=0;i<10;i++){
                float fi=float(i);
                float bx=(hash1(fi*1.3)-0.5)*1.4;
                float by=0.9-fract(t*0.25*(0.6+hash1(fi*5.1))+hash1(fi*9.2))*1.8;
                float br=0.05+0.05*hash1(fi*2.7);
                float d=abs(length(p-vec2(bx,by))-br);
                c+=acid*smoothstep(0.015,0.0,d)*0.8;
            }
            float ang=atan(p.y,p.x)+t*0.7;                                 // hazard blades
            float blade=step(0.0,cos(ang*3.0))*step(0.12,r)*step(r,0.36);
            float hub=step(r,0.07);
            c=mix(c,vec3(0.95,0.95,0.2),max(blade,hub)*0.85);
        }else if(kind==5){                                              // G&D: neon vinyl
            vec3 magenta=vec3(1.0,0.2,0.8), cyan=vec3(0.2,0.95,1.0);
            c=vec3(0.04,0.03,0.06)*(1.0+0.6*abs(sin(r*140.0)));
            float spin=a+t*2.4;
            c+=vec3(0.9)*pow(max(cos(spin*2.0),0.0),30.0)*smoothstep(0.25,0.9,r)*0.25;   // light sweep
            c=mix(c,mix(magenta,cyan,0.5+0.5*sin(t*1.5)),smoothstep(0.30,0.28,r));     // label
            c=mix(c,vec3(0.02),smoothstep(0.045,0.035,r));
            c+=mix(cyan,magenta,0.5+0.5*sin(a*2.0+t))*smoothstep(0.012,0.0,abs(r-0.86))*0.8;
        }else if(kind==6){                                              // INDIAN BRODER: mandala
            vec3 saffron=vec3(1.0,0.55,0.1), magenta=vec3(0.95,0.2,0.55), teal=vec3(0.1,0.75,0.7);
            c=mix(vec3(0.25,0.06,0.10),vec3(0.45,0.12,0.05),depth);
            float a1=a+t*0.35, a2=a-t*0.25;
            float petals1=smoothstep(0.02,-0.02,r-(0.62+0.18*abs(cos(a1*4.0))))*step(0.45,r);
            float petals2=smoothstep(0.02,-0.02,r-(0.40+0.12*abs(cos(a2*6.0))))*step(0.22,r);
            c=mix(c,saffron*(0.8+0.3*cos(a1*8.0)),petals1*0.75);
            c=mix(c,magenta,petals2*0.8);
            c=mix(c,teal,smoothstep(0.2,0.17,r));
            c+=vec3(1.0,0.85,0.4)*smoothstep(0.03,0.0,length(vec2(mod(a1,TAU/16.0)-TAU/32.0,(r-0.80)/0.8)*vec2(0.8,1.0)))*0.9;
            c+=vec3(1.0,0.9,0.6)*smoothstep(0.012,0.0,abs(r-0.21));
        }else if(kind==7){                                              // LEH?: football
            // Pitch: mowing stripes, the centre circle and the halfway line.
            float stripe=step(0.5,fract(p.x*3.2+0.25));
            c=mix(vec3(0.08,0.42,0.12),vec3(0.12,0.56,0.18),stripe)*(0.65+0.35*depth);
            c+=vec3(0.9)*smoothstep(0.014,0.0,abs(r-0.62))*0.55;
            c+=vec3(0.9)*smoothstep(0.012,0.0,abs(p.x))*step(0.36,r)*0.55;
            // Goal-net mesh towards the rim.
            vec2 net=abs(fract(p*9.0+vec2(0.0,t*0.15))-0.5);
            c+=vec3(0.85)*smoothstep(0.06,0.0,min(net.x,net.y))*smoothstep(0.70,0.95,r)*0.35;
            // The ball: a shaded sphere with pentagon patches, spinning.
            float br=0.42+0.015*sin(t*3.0);
            vec2 q=(p-vec2(0.0,0.04*abs(sin(t*2.2))))/br;
            float rq=length(q);
            if(rq<1.0){
                vec3 n=vec3(q,sqrt(1.0-rq*rq));
                float ang=t*1.4;
                n.xz=mat2(cos(ang),-sin(ang),sin(ang),cos(ang))*n.xz;
                n.yz=mat2(cos(0.5),-sin(0.5),sin(0.5),cos(0.5))*n.yz;
                const float G=1.618034;
                vec3 V[6]=vec3[6](vec3(0,1,G),vec3(0,-1,G),vec3(1,G,0),vec3(-1,G,0),vec3(G,0,1),vec3(-G,0,1));
                float best=0.0;
                for(int i=0;i<6;i++){ vec3 v=normalize(V[i]); best=max(best,abs(dot(n,v))); }
                float spot=smoothstep(0.885,0.9,best);
                vec3 ballCol=mix(vec3(0.97),vec3(0.06),spot);
                float light=0.35+0.65*max(dot(vec3(q,sqrt(1.0-rq*rq)),normalize(vec3(-0.4,-0.5,0.8))),0.0);
                ballCol*=light;
                ballCol+=vec3(1.0)*pow(max(dot(vec3(q,sqrt(1.0-rq*rq)),normalize(vec3(-0.4,-0.5,0.8))),0.0),24.0)*0.5;
                c=mix(c,ballCol,smoothstep(1.0,0.96,rq));
            }
        }
        // Sealed portals: desaturated and dimmed, but still alive.
        c=mix(c,vec3(dot(c,vec3(0.3,0.5,0.2))),locked*0.55)*mix(1.0,0.62+0.25*hover,locked);
        float ia=smoothstep(rimR+0.02,rimR-0.04,r)*0.95;
        col=over(col,vec4(c*ia,ia));
    }

    // Glowing frame.
    float rd=abs(r-rimR);
    float w=kind==3?2600.0:1500.0;
    float rimLine=exp(-rd*rd*w)*1.25+exp(-rd*rd*110.0)*0.45;
    vec3 frameCol=mix(rim,vec3(1.0),0.35);
    if(kind==5) frameCol=mix(vec3(1.0,0.25,0.85),vec3(0.25,0.95,1.0),0.5+0.5*sin(a*3.0+t*2.0));
    if(kind==6) frameCol=mix(vec3(1.0,0.6,0.15),vec3(1.0,0.85,0.4),0.5+0.5*cos(a*12.0));
    if(kind==7) frameCol=mix(vec3(0.95,1.0,0.95),vec3(0.35,1.0,0.45),step(0.5,fract(a/TAU*16.0+t*0.1)));
    col.rgb+=frameCol*rimLine*glowBoost;

    // Counter-rotating dashed orbit rings.
    float r1=1.14+0.03*hover, r2=1.27+0.04*hover;
    float dash1=step(0.45,fract(a/TAU*36.0+t*0.22));
    float f2=fract(a/TAU*12.0-t*0.16);
    float dash2=smoothstep(0.0,0.08,f2)*step(f2,0.62);
    col.rgb+=rim*smoothstep(0.013,0.0,abs(r-r1))*dash1*0.75*glowBoost;
    col.rgb+=accent*smoothstep(0.010,0.0,abs(r-r2))*dash2*0.55*glowBoost;

    col.rgb+=vec3(1.0,0.96,0.88)*flash*exp(-r*r*0.9)*1.5;
    Frag=col*alpha;
}
)";

float easeOutCubic(float t) { t = std::clamp(t, 0.0f, 1.0f); return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); }
float easeOutBack(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float c1 = 1.70158f, c3 = c1 + 1.0f;
    return 1.0f + c3 * std::pow(t - 1.0f, 3.0f) + c1 * std::pow(t - 1.0f, 2.0f);
}

struct PortalDef {
    PortalId id;
    const char* title;
    const char* subtitle;
    PortalState state;
    glm::vec3 rim, deep, accent;
    glm::vec2 slot;       // at 16:9
    float radius;
};
const PortalDef DEFS[PortalManager::COUNT] = {
    {PortalId::RichRich, "RICH RICH", "Money. Lots of it.", PortalState::Playable,
     {1.0f, 0.76f, 0.28f}, {0.36f, 0.17f, 0.02f}, {1.0f, 0.95f, 0.72f}, {0.30f, 0.50f}, 0.110f},
    {PortalId::CutiePatpoti, "CUTIE PATPOTI", "Win her heart", PortalState::Playable,
     {1.0f, 0.55f, 0.70f}, {0.38f, 0.07f, 0.20f}, {1.0f, 0.86f, 0.90f}, {0.70f, 0.50f}, 0.110f},
    {PortalId::FinalTreat, "THE FINAL TREAT", "Mared's certificate", PortalState::Locked,
     {0.78f, 0.46f, 1.0f}, {0.16f, 0.04f, 0.34f}, {0.96f, 0.78f, 1.0f}, {0.50f, 0.405f}, 0.095f},
    {PortalId::SoWhat, "SO WHAT?", "Captain Micho's gym", PortalState::ComingSoon,
     {1.0f, 0.42f, 0.18f}, {0.12f, 0.10f, 0.10f}, {1.0f, 0.55f, 0.30f}, {0.100f, 0.300f}, 0.068f},
    {PortalId::ToxicMasculinity, "TOXIC MASCULINITY", "El Kabeer Awy", PortalState::ComingSoon,
     {0.50f, 1.0f, 0.25f}, {0.10f, 0.20f, 0.04f}, {0.85f, 1.0f, 0.40f}, {0.130f, 0.665f}, 0.068f},
    {PortalId::GandD, "G&D", "H. Dabour", PortalState::ComingSoon,
     {1.0f, 0.30f, 0.85f}, {0.08f, 0.04f, 0.14f}, {0.30f, 0.95f, 1.0f}, {0.900f, 0.300f}, 0.068f},
    {PortalId::IndianBroder, "INDIAN BRODER", "Namaste, broder", PortalState::ComingSoon,
     {1.0f, 0.60f, 0.15f}, {0.30f, 0.08f, 0.08f}, {0.20f, 0.85f, 0.75f}, {0.870f, 0.665f}, 0.068f},
    {PortalId::Leh, "LEH?", "Hasan Shehata", PortalState::ComingSoon,
     {0.35f, 1.0f, 0.45f}, {0.03f, 0.25f, 0.08f}, {0.95f, 1.0f, 0.95f}, {0.500f, 0.180f}, 0.058f},
};
}  // namespace

bool PortalManager::initGL() {
    program_ = gfx::makeProgram(portalVS, portalFS);
    auto U = [&](const char* n) { return glGetUniformLocation(program_, n); };
    u_ = {U("screen"), U("center"), U("extent"), U("radius"), U("time"), U("kind"), U("rim"),
          U("deep"), U("accent"), U("hover"), U("flash"), U("alpha"), U("locked")};
    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindVertexArray(0);
    for (int i = 0; i < COUNT; ++i) {
        Portal& p = portals_[i];
        const PortalDef& d = DEFS[i];
        p.id = d.id;
        p.title = d.title;
        p.subtitle = d.subtitle;
        p.state = d.state;
        p.rim = d.rim; p.deep = d.deep; p.accent = d.accent;
        p.kind = i;
        p.baseRadius = d.radius;
    }
    return program_ != 0;
}

void PortalManager::destroyGL() {
    if (program_) glDeleteProgram(program_);
    glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &vbo_);
    program_ = vao_ = vbo_ = 0;
}

void PortalManager::layout(float aspect) {
    // Slots are designed for 16:9; horizontal offsets scale with the screen shape.
    const float k = std::clamp((16.0f / 9.0f) / std::max(aspect, 0.5f), 0.8f, 1.12f);
    for (int i = 0; i < COUNT; ++i) {
        const glm::vec2 s = DEFS[i].slot;
        portals_[i].slot = {0.5f + (s.x - 0.5f) * k, s.y};
    }
}

void PortalManager::begin(glm::vec2 lampUv, float aspect, bool quick) {
    lampUv_ = lampUv;
    elapsed_ = 0.0f;
    emergeDuration_ = quick ? 0.75f : 1.15f;
    stagger_ = quick ? 0.05f : 0.12f;
    emergeEnd_ = emergeDuration_ + float(COUNT - 1) * stagger_ + 0.05f;
    selected_ = -1;
    layout(aspect);
    for (Portal& p : portals_) {
        p.pos = lampUv;
        p.radius = 0.0f;
        p.appear = 0.0f;
        p.hover = p.progress = p.touchTime = 0.0f;
        p.hovered = false;
        p.alpha = 1.0f;
    }
    events_.push(GameEvent::PortalsEmerge);
}

int PortalManager::hovered() const {
    for (int i = 0; i < COUNT; ++i) if (portals_[i].hovered) return i;
    return -1;
}

void PortalManager::forceSelect(int i) {
    if (i < 0 || i >= COUNT || selected_ >= 0) return;
    if (!portals_[i].playable()) {
        events_.push(portals_[i].state == PortalState::ComingSoon ? GameEvent::PortalComingSoonTouch
                                                                 : GameEvent::PortalLockedTouch);
        portals_[i].touchTime = 0.01f;
        return;
    }
    selected_ = i;
    selectedAt_ = elapsed_;
    portals_[i].progress = 1.0f;
    events_.push(GameEvent::PortalSelected);
}

void PortalManager::setProgress(int i, float progress) {
    if (i < 0 || i >= COUNT || selected_ >= 0 || !portals_[i].playable()) return;
    portals_[i].progress = std::clamp(progress, 0.0f, 1.0f);
}

bool PortalManager::confirm(int i, float aspect, ParticleSystem& ps) {
    if (i < 0 || i >= COUNT || selected_ >= 0 || !ready() || !portals_[i].playable()) return false;
    selectWithBurst(i, aspect, ps);
    return true;
}

void PortalManager::selectWithBurst(int i, float aspect, ParticleSystem& ps) {
    Portal& p = portals_[i];
    p.progress = 1.0f;
    selected_ = i;
    selectedAt_ = elapsed_;
    events_.push(GameEvent::PortalSelected);
    for (int k = 0; k < 70; ++k) {    // confirmation burst
        Particle* s = ps.emit();
        if (!s) break;
        const float ang = ps.random01() * 6.2831853f, sp = 0.15f + ps.random01() * 0.55f;
        s->pos = p.pos;
        s->vel = glm::vec2(std::cos(ang) / aspect, std::sin(ang)) * sp;
        s->drag = 2.5f;
        s->life = 0.6f + ps.random01() * 0.6f;
        s->size = 0.012f + ps.random01() * 0.02f;
        s->kind = i == int(PortalId::CutiePatpoti) && k % 2 ? ParticleKind::Heart
                  : k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
        if (s->kind == ParticleKind::Heart) s->size *= 1.6f;
        s->color = glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.4f), 1.0f);
        s->fadeIn = 0.02f;
    }
}

void PortalManager::startUnlock(PortalId id) {
    Portal& p = portals_[int(id)];
    if (p.state != PortalState::Locked) return;
    p.unlockTime = 0.0f;
}

bool PortalManager::unlocking() const {
    for (const Portal& p : portals_) if (p.unlockTime >= 0.0f) return true;
    return false;
}

void PortalManager::setLockHint(const std::string& line1, bool done1, const std::string& line2, bool done2) {
    hint1_ = line1; hint2_ = line2; hintDone1_ = done1; hintDone2_ = done2;
}

int PortalManager::update(float dt, const HandState* hands, size_t handCount, float aspect, float time,
                          ParticleSystem& ps) {
    elapsed_ += dt;
    int newlySelected = -1;
    // Which portal (if any) a hand is in: the closest one wins.
    int under = -1;
    float underDist = 1e9f;
    if (ready() && selected_ < 0) {
        for (int i = 0; i < COUNT; ++i) {
            const Portal& p = portals_[i];
            for (size_t h = 0; h < handCount; ++h) {
                if (!hands[h].present) continue;
                const float d = std::min(aspectDistance(hands[h].palm, p.pos, aspect),
                                         aspectDistance(hands[h].indexTip, p.pos, aspect));
                const float limit = p.radius * (p.hovered ? 1.28f : 1.05f);   // hysteresis
                if (d < limit && d < underDist) { under = i; underDist = d; }
            }
        }
    }
    for (int i = 0; i < COUNT; ++i) {
        Portal& p = portals_[i];
        const float local = (elapsed_ - stagger_ * float(i)) / emergeDuration_;
        const float e = easeOutCubic(local);
        const glm::vec2 ctrl(glm::mix(lampUv_.x, p.slot.x, 0.35f), std::min(lampUv_.y, p.slot.y) - 0.22f);
        const glm::vec2 path = (1.0f - e) * (1.0f - e) * lampUv_ + 2.0f * (1.0f - e) * e * ctrl + e * e * p.slot;
        const float floatY = 0.010f * std::sin(time * 1.1f + float(i) * 2.1f);
        const float floatX = 0.004f * std::sin(time * 0.7f + float(i) * 1.3f);
        // Sealed portals tremble while a hand pokes them.
        const float shake = p.touchTime > 0.0f ? 0.006f * std::sin(p.touchTime * 40.0f) * std::exp(-p.touchTime * 2.5f) : 0.0f;
        float unlockShake = 0.0f;
        if (p.unlockTime >= 0.0f && p.unlockTime < UNLOCK_BURST_AT)
            unlockShake = 0.008f * (p.unlockTime / UNLOCK_BURST_AT) * std::sin(p.unlockTime * 55.0f);
        p.pos = path + glm::vec2(floatX + shake + unlockShake, floatY) * std::clamp(local, 0.0f, 1.0f);
        p.appear = std::clamp(local, 0.0f, 1.0f);
        const bool wasHovered = p.hovered;
        p.hovered = (i == under);
        if (p.hovered && !wasHovered) {
            if (p.playable()) events_.push(GameEvent::PortalHover);
            else if (p.state == PortalState::ComingSoon) events_.push(GameEvent::PortalComingSoonTouch);
            else if (p.unlockTime < 0.0f) events_.push(GameEvent::PortalLockedTouch);
        }
        p.hover += ((p.hovered ? 1.0f : 0.0f) - p.hover) * (1.0f - std::exp(-dt * 9.0f));
        p.radius = p.baseRadius * easeOutBack(local) * (1.0f + 0.14f * p.hover);

        // Unlock animation: shaking, then the seal bursts and the portal opens.
        if (p.unlockTime >= 0.0f) {
            const float before = p.unlockTime;
            p.unlockTime += dt;
            if (before < UNLOCK_BURST_AT && p.unlockTime >= UNLOCK_BURST_AT) {
                p.state = PortalState::Playable;
                events_.push(GameEvent::PortalUnlocked);
                for (int k = 0; k < 140; ++k) {
                    Particle* s = ps.emit();
                    if (!s) break;
                    const float ang = ps.random01() * 6.2831853f, sp = 0.2f + ps.random01() * 0.8f;
                    s->pos = p.pos;
                    s->vel = glm::vec2(std::cos(ang) / aspect, std::sin(ang)) * sp;
                    s->drag = 2.2f;
                    s->life = 0.8f + ps.random01() * 0.9f;
                    s->size = 0.010f + ps.random01() * 0.022f;
                    s->kind = k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
                    s->color = glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.3f + 0.5f * ps.random01()), 1.0f);
                    s->fadeIn = 0.02f;
                }
            }
            if (p.unlockTime >= UNLOCK_SECONDS) p.unlockTime = -1.0f;
        }

        if (!p.playable()) {
            p.touchTime = p.hovered ? p.touchTime + dt : std::max(0.0f, p.touchTime - dt * 2.0f);
            p.progress = 0.0f;
        } else if (selected_ < 0 && externalDwell_) {
            if (!p.hovered) p.progress = 0.0f;   // leaving cancels at once; the caller drives the rest
        } else if (selected_ < 0) {
            if (p.hovered) p.progress += dt / DWELL_SECONDS;
            else p.progress = std::max(0.0f, p.progress - dt / 0.6f);
            if (p.progress >= 1.0f) {
                selectWithBurst(i, aspect, ps);
                newlySelected = i;
            }
        }
        if (selected_ >= 0 && selected_ != i) p.alpha = std::max(0.0f, p.alpha - dt / 0.35f);

        // Ambient particles in each portal's own style.
        if (p.appear > 0.0f && p.alpha > 0.0f) {
            const bool sealed = !p.playable();
            const float rate = p.appear < 1.0f ? 30.0f : (sealed ? 2.5f : 6.0f) + 10.0f * p.hover;
            emitAccumulator_ += dt * rate;
            while (emitAccumulator_ >= 1.0f) {
                emitAccumulator_ -= 1.0f;
                Particle* s = ps.emit();
                if (!s) break;
                const float ang = ps.random01() * 6.2831853f;
                const float rr = p.radius * (p.appear < 1.0f ? ps.random01() * 0.5f : 1.05f + ps.random01() * 0.3f);
                s->pos = p.pos + glm::vec2(std::cos(ang) * rr / aspect, std::sin(ang) * rr);
                s->swirlCenter = p.pos;
                s->swirl = 0.05f;
                s->vel = glm::vec2(0.0f, -0.02f);
                s->life = 0.8f + ps.random01() * 0.9f;
                s->size = 0.004f + ps.random01() * 0.008f;
                s->kind = ParticleKind::Mote;
                s->color = glm::vec4(glm::mix(p.rim, p.accent, ps.random01()), (sealed ? 0.5f : 0.9f) * p.alpha);
                switch (p.id) {
                    case PortalId::CutiePatpoti:   // rising little hearts
                        s->kind = ParticleKind::Heart; s->size = 0.010f + ps.random01() * 0.008f;
                        s->vel = {0.0f, -0.05f}; s->color.a = 0.8f * p.alpha; break;
                    case PortalId::ToxicMasculinity:   // drips falling from the rim
                        s->pos = p.pos + glm::vec2((ps.random01() - 0.5f) * p.radius / aspect, p.radius * 1.05f);
                        s->vel = {0.0f, 0.05f}; s->gravity = 0.12f; s->swirl = 0.0f; break;
                    case PortalId::GandD:   // fast sparks flying out on the beat
                        s->kind = ParticleKind::Spark; s->vel = glm::vec2(std::cos(ang) / aspect, std::sin(ang)) * 0.12f;
                        s->swirl = 0.0f; s->life = 0.5f; break;
                    case PortalId::SoWhat:   // sweat / steel sparks
                        s->kind = ParticleKind::Spark; s->gravity = 0.25f; s->vel = {0.0f, -0.08f}; s->swirl = 0.0f; break;
                    case PortalId::Leh:   // white and green confetti bursting out like a goal celebration
                        s->kind = ParticleKind::Spark; s->vel = glm::vec2(std::cos(ang) / aspect, std::sin(ang)) * 0.08f;
                        s->gravity = 0.10f; s->swirl = 0.0f; s->life = 0.9f;
                        s->color = ps.random01() < 0.5f ? glm::vec4(0.95f, 1.0f, 0.95f, 0.85f * p.alpha)
                                                        : glm::vec4(0.35f, 1.0f, 0.45f, 0.85f * p.alpha);
                        break;
                    case PortalId::IndianBroder:   // marigold petals drifting
                        s->size = 0.008f + ps.random01() * 0.006f; s->vel = {0.0f, 0.03f}; s->swirl = 0.03f; break;
                    default: break;
                }
            }
        }
    }
    return newlySelected;
}

void PortalManager::drawPortal(Ui& ui, const Portal& p, glm::vec2 centerPx, float radiusPx, float time, float flash,
                               float alpha) {
    if (radiusPx < 1.0f || alpha <= 0.0f) return;
    glUseProgram(program_);
    const glm::vec2 screen = ui.size();
    const glm::vec2 extent(radiusPx * 2.0f);
    glUniform2fv(u_.screen, 1, glm::value_ptr(screen));
    glUniform2fv(u_.center, 1, glm::value_ptr(centerPx));
    glUniform2fv(u_.extent, 1, glm::value_ptr(extent));
    glUniform1f(u_.radius, radiusPx);
    glUniform1f(u_.time, time);
    glUniform1i(u_.kind, p.kind);
    glUniform3fv(u_.rim, 1, glm::value_ptr(p.rim));
    glUniform3fv(u_.deep, 1, glm::value_ptr(p.deep));
    glUniform3fv(u_.accent, 1, glm::value_ptr(p.accent));
    glUniform1f(u_.hover, p.hover);
    glUniform1f(u_.flash, flash);
    glUniform1f(u_.alpha, alpha);
    float locked = p.playable() ? 0.0f : 1.0f;
    if (p.unlockTime >= 0.0f) locked = std::clamp(1.0f - (p.unlockTime - UNLOCK_BURST_AT) / 0.4f, 0.0f, 1.0f);
    glUniform1f(u_.locked, locked);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void PortalManager::render(Ui& ui, float aspect, float time) {
    (void)aspect;
    const float s = ui.scale();
    const float H = ui.size().y;
    const float headerA = std::clamp((elapsed_ - 0.4f) / 0.6f, 0.0f, 1.0f) * (selected_ >= 0 ? 0.0f : 1.0f);
    if (headerA > 0.0f) {
        TextStyle title;
        title.color = glm::vec4(1.0f, 0.93f, 0.74f, headerA);
        title.glow = glm::vec4(1.0f, 0.72f, 0.30f, 0.55f * headerA);
        title.glowWidth = 8.0f * s;
        title.shadow.a *= headerA;
        title.tracking = 0.04f;
        ui.text(Font::Title, "Choose Your Wish", ui.size() * glm::vec2(0.5f, 0.062f), 34.0f * s, Align::Center, title);
        TextStyle sub;
        sub.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.78f * headerA);
        sub.shadow.a *= headerA;
        ui.text(Font::Body, "Hold your hand inside a portal to enter", ui.size() * glm::vec2(0.5f, 0.945f), 17.0f * s,
                Align::Center, sub);
    }
    for (int i = 0; i < COUNT; ++i) {
        const Portal& p = portals_[i];
        if (p.appear <= 0.0f || p.alpha <= 0.0f) continue;
        const glm::vec2 c = ui.uvToPx(p.pos);
        const float rPx = p.radius * H;
        const bool small = p.state == PortalState::ComingSoon;
        float flash = 0.0f;
        if (selected_ == i) flash = std::exp(-(elapsed_ - selectedAt_) * 5.0f);
        if (p.unlockTime >= UNLOCK_BURST_AT) flash = std::exp(-(p.unlockTime - UNLOCK_BURST_AT) * 3.0f) * 1.5f;
        const float pool = p.playable() ? 0.22f : 0.10f;
        ui.glow(c, rPx * 2.6f, glm::vec4(p.rim, pool * p.alpha * (0.7f + 0.8f * p.hover)));
        drawPortal(ui, p, c, rPx, time + float(i) * 7.3f, flash, p.alpha);

        if (p.unlockTime >= UNLOCK_BURST_AT) {   // shockwave rings after the seal breaks
            const float u = (p.unlockTime - UNLOCK_BURST_AT) / (UNLOCK_SECONDS - UNLOCK_BURST_AT);
            ui.ring(c, rPx * (1.2f + 3.0f * u), (8.0f * (1.0f - u) + 1.0f) * s, glm::vec4(p.accent, 1.0f - u), 18.0f * s);
            ui.ring(c, rPx * (1.0f + 1.8f * u), 3.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, (1.0f - u) * 0.8f), 8.0f * s);
        }
        // Dwell progress arc with a glowing head.
        if (p.playable() && p.progress > 0.0f) {
            const float ringR = rPx * 1.42f;
            ui.ring(c, ringR, 5.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.18f * p.alpha), 0.0f);
            ui.ring(c, ringR, 6.0f * s, glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.35f), p.alpha), 10.0f * s, 0.0f,
                    p.progress);
            const float a = p.progress * 6.2831853f;
            ui.glow(c + glm::vec2(std::sin(a), -std::cos(a)) * ringR, 22.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.9f * p.alpha));
        }
        // Lock on THE FINAL TREAT (it shakes, glows and bursts during the unlock).
        if (p.state == PortalState::Locked || (p.unlockTime >= 0.0f && p.unlockTime < UNLOCK_BURST_AT + 0.25f)) {
            float k = 1.0f;
            if (p.unlockTime >= UNLOCK_BURST_AT) k = 1.0f - (p.unlockTime - UNLOCK_BURST_AT) / 0.25f;
            const float lockGlow = p.unlockTime >= 0.0f ? 30.0f * (p.unlockTime / UNLOCK_BURST_AT) : 10.0f;
            const float grow = p.unlockTime >= UNLOCK_BURST_AT ? 1.0f + 1.5f * (1.0f - k) : 1.0f;
            ui.icon(Icon::Lock, c, rPx * 0.34f * grow, glm::vec4(0.95f, 0.88f, 1.0f, 0.95f * p.appear * k), lockGlow * s);
        }
        // Completed badge.
        if (p.completed) {
            const glm::vec2 b = c + glm::vec2(rPx * 0.78f, -rPx * 0.78f);
            ui.disc(b, 15.0f * s, glm::vec4(1.0f, 0.88f, 0.45f, p.alpha), glm::vec4(0.85f, 0.55f, 0.12f, p.alpha),
                    glm::vec4(1.0f, 0.97f, 0.8f, p.alpha), 2.0f * s, 10.0f * s, glm::vec4(1.0f, 0.75f, 0.3f, 0.6f * p.alpha));
            ui.icon(Icon::Check, b, 9.0f * s, glm::vec4(0.25f, 0.12f, 0.0f, p.alpha));
        }
        // Labels.
        const float la = std::clamp((p.appear - 0.6f) / 0.4f, 0.0f, 1.0f) * p.alpha;
        if (la <= 0.0f) continue;
        // LEH? sits at the top centre: its title goes on the left and its tag on
        // the right, so the top stays symmetric and clear of THE FINAL TREAT.
        const bool sideLabel = p.id == PortalId::Leh;
        const float side = rPx * 1.45f + 56.0f * s;
        const glm::vec2 labelPos = sideLabel ? c + glm::vec2(-side, 0.0f) : c + glm::vec2(0.0f, rPx * 1.55f + 6.0f * s);
        TextStyle t;
        t.color = glm::vec4(glm::mix(glm::vec3(1.0f), p.rim, 0.25f), la * (small ? 0.85f : 1.0f));
        t.glow = glm::vec4(p.rim, (0.30f + 0.45f * p.hover) * la);
        t.glowWidth = 6.0f * s;
        t.shadow.a *= la;
        t.tracking = 0.03f;
        const float titlePx = (small ? 15.0f : 21.0f) * s + 2.0f * p.hover * s;
        glm::vec2 titlePos = labelPos;
        if (sideLabel)   // mirror the tag: same gap on both sides of the portal
            titlePos.x = c.x - (side - 52.0f * s) - ui.measure(Font::Title, p.title, titlePx, t.tracking) * 0.5f;
        ui.text(Font::Title, p.title, titlePos, titlePx, Align::Center, t);
        TextStyle sub;
        sub.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.75f * la);
        sub.shadow.a *= la;
        const glm::vec2 subPos = sideLabel ? c + glm::vec2(side, 0.0f)
                                           : labelPos + glm::vec2(0.0f, (small ? 21.0f : 26.0f) * s);
        if (p.state == PortalState::ComingSoon) {
            // A small "COMING SOON" tag: dark lettering on a light plate.
            PanelStyle tag;
            tag.top = glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.7f), 0.9f * la);
            tag.bottom = glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.45f), 0.9f * la);
            tag.border = glm::vec4(0.0f);
            tag.shadow = 0.3f * la;
            ui.panel(subPos, glm::vec2(52.0f, 10.0f) * s, 10.0f * s, tag);
            TextStyle tt;
            tt.color = glm::vec4(0.12f, 0.07f, 0.05f, la);
            tt.shadow = glm::vec4(0.0f);
            tt.tracking = 0.1f;
            ui.text(Font::Bold, "COMING SOON", subPos, 10.5f * s, Align::Center, tt);
            if (p.touchTime > 0.0f) {
                TextStyle msg = sub;
                msg.color.a = std::min(1.0f, p.touchTime * 4.0f) * la;
                ui.text(Font::Body, p.subtitle, (sideLabel ? labelPos : subPos) + glm::vec2(0.0f, 19.0f * s), 12.5f * s,
                        Align::Center, msg);
            }
        } else if (p.state == PortalState::Locked || p.unlockTime >= 0.0f) {
            if (p.unlockTime >= UNLOCK_BURST_AT) {
                TextStyle un = t;
                un.color = glm::vec4(1.0f, 0.95f, 1.0f, la);
                ui.text(Font::Title, "UNLOCKED!", subPos + glm::vec2(0.0f, 2.0f * s), 18.0f * s, Align::Center, un);
            } else {
                TextStyle lk = sub;
                lk.color = glm::vec4(0.95f, 0.85f, 1.0f, (0.75f + 0.25f * std::min(1.0f, p.touchTime * 3.0f)) * la);
                ui.text(Font::Body, "LOCKED - complete both wishes first", subPos, 13.5f * s, Align::Center, lk);
                // Progress towards the unlock: one line per required game.
                const std::string* lines[2] = {&hint1_, &hint2_};
                const bool done[2] = {hintDone1_, hintDone2_};
                for (int k = 0; k < 2; ++k) {
                    if (lines[k]->empty()) continue;
                    const glm::vec2 lp = subPos + glm::vec2(0.0f, (20.0f + 18.0f * float(k)) * s);
                    TextStyle hs = sub;
                    hs.color = done[k] ? glm::vec4(1.0f, 0.88f, 0.45f, la) : glm::vec4(1.0f, 1.0f, 1.0f, 0.6f * la);
                    ui.text(Font::Body, (done[k] ? "\xE2\x9C\x93 " : "\xE2\x80\xA2 ") + *lines[k], lp, 12.5f * s,
                            Align::Center, hs);
                }
            }
        } else {
            std::string line = p.subtitle;
            if (p.completed) line = "COMPLETED - play again?";
            if (p.hovered) line = "Hold to enter...";
            if (p.completed && !p.hovered) sub.color = glm::vec4(1.0f, 0.88f, 0.45f, 0.9f * la);
            ui.text(Font::Body, line, subPos, 15.0f * s, Align::Center, sub);
        }
    }
}

void PortalManager::renderZoom(Ui& ui, float aspect, float time, float t) {
    (void)aspect;
    if (selected_ < 0) return;
    const Portal& p = portals_[selected_];
    const glm::vec2 screen = ui.size();
    const float grow = std::clamp(t / ZOOM_SECONDS, 0.0f, 1.0f);
    const float diag = glm::length(screen);
    const float startR = 0.20f * screen.y;   // where the cinematic close-up left it
    const float rPx = startR + diag * 1.1f * grow * grow * grow;
    const glm::vec2 c = screen * glm::vec2(0.5f, 0.47f);
    Portal shown = p;
    shown.hover = 1.0f;
    ui.glow(c, rPx * 2.4f, glm::vec4(p.rim, 0.35f));
    drawPortal(ui, shown, c, rPx, time, grow * grow * 0.8f, 1.0f);
}

void PortalManager::renderFocus(Ui& ui, float time, float t, float focus) {
    if (selected_ < 0) return;
    const Portal& p = portals_[selected_];
    const glm::vec2 screen = ui.size();
    const float e = easeOutCubic(focus);
    const glm::vec2 c = glm::mix(ui.uvToPx(p.pos), screen * glm::vec2(0.5f, 0.47f), e);
    const float rPx = glm::mix(p.radius * screen.y, 0.20f * screen.y, e) * (1.0f + 0.015f * std::sin(t * 2.0f));
    Portal shown = p;
    shown.hover = 0.6f + 0.4f * e;
    ui.glow(c, rPx * 2.8f, glm::vec4(p.rim, 0.30f));
    drawPortal(ui, shown, c, rPx, time, 0.0f, 1.0f);
}
