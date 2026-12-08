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

// One portal: glowing flame-edged rim, counter-rotating dashed orbit rings,
// a spiralling vortex interior, and an identity layer: orbiting spinning
// coins (gold), a rotating circle of runes and a hexagram (arcane), or a
// slow frosted crystal swirl (the locked third portal).
const char* portalFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform float radius, time, hover, flash, alpha, locked;
uniform int kind;
uniform vec3 rim, deep, accent;
const float TAU=6.28318530718;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
float noise(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){ float v=0.0,a=0.5; for(int i=0;i<5;++i){ v+=a*noise(p); p=p*2.03+vec2(3.1,1.7); a*=0.5; } return v; }
float sdSeg(vec2 p,vec2 a,vec2 b){ vec2 pa=p-a,ba=b-a; return length(pa-ba*clamp(dot(pa,ba)/dot(ba,ba),0.0,1.0)); }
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
void main(){
    vec2 p=Local/radius;
    float r=length(p), a=atan(p.y,p.x);
    vec2 dir=vec2(cos(a),sin(a));
    float t=time*(kind==2?0.4:1.0);
    float glowBoost=1.0+hover*0.9;
    float fl=fbm(dir*2.2+vec2(t*0.7,-t*0.5));
    float rimR=1.0+(fl-0.5)*0.08*(1.0+hover);
    vec4 col=vec4(0.0);

    // Outer halo.
    float outside=max(r-rimR,0.0);
    col.rgb+=rim*exp(-outside*(6.5-hover*2.5))*step(rimR,r)*(0.50+0.55*hover)*(1.0-locked*0.35);

    // Vortex interior.
    if(r<rimR+0.03){
        float lr=log(max(r,0.015));
        float sw=a+lr*-2.4+t*1.3;
        vec2 sp=vec2(cos(sw),sin(sw));
        float n=fbm(sp*1.8+vec2(lr*1.4-t*0.8,t*0.2));
        float arms=0.5+0.5*sin(sw*3.0+n*3.5);
        float depth=smoothstep(0.0,0.95,r);
        vec3 c=mix(deep*0.18,deep,depth);
        c=mix(c,rim,pow(arms,3.0)*0.55*depth*(0.5+0.9*n));
        c+=rim*pow(n,3.0)*0.55;
        c+=accent*exp(-r*r*12.0)*0.95;                       // bright eye of the vortex
        if(kind==0){
            for(int i=0;i<7;i++){                             // spinning coins orbiting inside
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
            vec2 g=vec2(a/TAU*40.0,lr*6.0-t*1.5);             // gold dust streaming inwards
            float h=hash(floor(g));
            c+=vec3(1.0,0.85,0.4)*step(0.92,h)*smoothstep(0.35,0.0,length(fract(g)-0.5))*(0.5+0.5*sin(t*6.0+h*40.0));
        }else if(kind==1){
            float ringR=0.64;
            float ra=a+t*0.4;
            float seg=TAU/8.0;
            float idx=floor(ra/seg+0.5);
            vec2 q=vec2((ra-idx*seg)*ringR,r-ringR)/0.12;
            int rid=int(mod(idx,6.0));
            float glyph=smoothstep(0.17,0.06,rune(rid,q))*step(abs(q.x),1.2)*step(abs(q.y),1.4);
            c=mix(c,accent*1.35,glyph*0.9);
            c+=accent*smoothstep(0.012,0.0,abs(r-0.82))*0.5;  // inner circle line
            c+=accent*smoothstep(0.010,0.0,abs(r-0.47))*0.4;
            float b=-t*0.3;                                   // rotating hexagram
            float tri=1e3;
            for(int k=0;k<6;k++){
                float a0=b+float(k)*TAU/3.0+(k>=3?TAU/6.0:0.0);
                float a1=a0+TAU/3.0;
                tri=min(tri,sdSeg(p,0.45*vec2(cos(a0),sin(a0)),0.45*vec2(cos(a1),sin(a1))));
            }
            c+=accent*smoothstep(0.014,0.0,tri)*0.85;
        }else{
            float facets=abs(sin(a*6.0+fbm(p*3.0+t*0.2)*2.0));
            c=mix(c,vec3(dot(c,vec3(0.33))),0.4);
            c+=vec3(0.55,0.8,1.0)*smoothstep(0.06,0.0,facets)*smoothstep(0.15,0.9,r)*0.35;
            c*=0.75;
        }
        float ia=smoothstep(rimR+0.02,rimR-0.04,r)*0.95;
        col=over(col,vec4(c*ia,ia));
    }

    // Bright flame rim.
    float rd=abs(r-rimR);
    float rimLine=exp(-rd*rd*1500.0)*1.25+exp(-rd*rd*110.0)*0.45;
    col.rgb+=mix(rim,vec3(1.0),0.35)*rimLine*glowBoost*(1.0-locked*0.3);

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

    Portal& rich = portals_[0];
    rich.id = PortalId::RichRich;
    rich.title = "I Want to Rich Rich";
    rich.subtitle = "Magnetic money hunt";
    rich.rim = {1.0f, 0.76f, 0.28f}; rich.deep = {0.36f, 0.17f, 0.02f}; rich.accent = {1.0f, 0.95f, 0.72f};
    rich.kind = 0;
    Portal& treat = portals_[1];
    treat.id = PortalId::FinalTreat;
    treat.title = "The Final Treat";
    treat.subtitle = "Weave the spell";
    treat.rim = {0.78f, 0.46f, 1.0f}; treat.deep = {0.16f, 0.04f, 0.34f}; treat.accent = {0.96f, 0.78f, 1.0f};
    treat.kind = 1;
    Portal& third = portals_[2];
    third.id = PortalId::Third;
    third.title = "The Third Wish";
    third.subtitle = "Coming soon";
    third.locked = true;
    third.rim = {0.42f, 0.72f, 1.0f}; third.deep = {0.03f, 0.11f, 0.30f}; third.accent = {0.78f, 0.93f, 1.0f};
    third.kind = 2;
    return program_ != 0;
}

void PortalManager::destroyGL() {
    if (program_) glDeleteProgram(program_);
    glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &vbo_);
    program_ = vao_ = vbo_ = 0;
}

void PortalManager::begin(glm::vec2 lampUv, float aspect, bool quick) {
    lampUv_ = lampUv;
    elapsed_ = 0.0f;
    emergeDuration_ = quick ? 0.75f : 1.15f;
    const float stagger = quick ? 0.08f : 0.2f;
    emergeEnd_ = emergeDuration_ + 2.0f * stagger + 0.05f;
    selected_ = -1;
    // Balanced arc: the middle portal sits a little higher.
    const float spread = std::clamp(0.30f * (16.0f / 9.0f) / std::max(aspect, 0.5f), 0.24f, 0.31f);
    const glm::vec2 slots[3] = {{0.5f - spread, 0.44f}, {0.5f, 0.37f}, {0.5f + spread, 0.44f}};
    for (int i = 0; i < 3; ++i) {
        Portal& p = portals_[i];
        p.slot = slots[i];
        p.pos = lampUv;
        p.radius = 0.0f;
        p.appear = 0.0f;
        p.hover = p.progress = p.lockedHover = 0.0f;
        p.hovered = false;
        p.alpha = 1.0f;
    }
}

int PortalManager::hovered() const {
    for (int i = 0; i < 3; ++i) if (portals_[i].hovered) return i;
    return -1;
}

void PortalManager::forceSelect(int i) {
    if (i < 0 || i > 2 || portals_[i].locked || selected_ >= 0) return;
    selected_ = i;
    selectedAt_ = elapsed_;
    portals_[i].progress = 1.0f;
}

int PortalManager::update(float dt, const HandState* hands, size_t handCount, float aspect, float time,
                          ParticleSystem& ps) {
    elapsed_ += dt;
    const float stagger = (emergeEnd_ - emergeDuration_ - 0.05f) * 0.5f;
    int newlySelected = -1;
    // Which portal (if any) a hand is resting in: the closest one wins.
    int under = -1;
    float underDist = 1e9f;
    if (ready() && selected_ < 0) {
        for (int i = 0; i < 3; ++i) {
            const Portal& p = portals_[i];
            for (size_t h = 0; h < handCount; ++h) {
                if (!hands[h].present) continue;
                const float d = std::min(aspectDistance(hands[h].palm, p.pos, aspect),
                                         aspectDistance(hands[h].indexTip, p.pos, aspect));
                // Hysteresis: once hovered, the hand may drift a little further out.
                const float limit = p.radius * (p.hovered ? 1.28f : 1.0f);
                if (d < limit && d < underDist) { under = i; underDist = d; }
            }
        }
    }
    for (int i = 0; i < 3; ++i) {
        Portal& p = portals_[i];
        const float local = (elapsed_ - stagger * float(i)) / emergeDuration_;
        const float e = easeOutCubic(local);
        // Fly out of the lamp along an arc that rises above the final slot.
        const glm::vec2 ctrl(glm::mix(lampUv_.x, p.slot.x, 0.35f), std::min(lampUv_.y, p.slot.y) - 0.22f);
        const glm::vec2 path = (1.0f - e) * (1.0f - e) * lampUv_ + 2.0f * (1.0f - e) * e * ctrl + e * e * p.slot;
        const float floatY = 0.010f * std::sin(time * 1.1f + float(i) * 2.1f);
        const float floatX = 0.004f * std::sin(time * 0.7f + float(i) * 1.3f);
        p.pos = path + glm::vec2(floatX, floatY) * std::clamp(local, 0.0f, 1.0f);
        p.appear = std::clamp(local, 0.0f, 1.0f);
        p.hovered = (i == under);
        p.hover += ((p.hovered ? 1.0f : 0.0f) - p.hover) * (1.0f - std::exp(-dt * 9.0f));
        p.radius = p.baseRadius * easeOutBack(local) * (1.0f + 0.12f * p.hover);
        if (p.locked) {
            p.lockedHover = p.hovered ? p.lockedHover + dt : 0.0f;
            p.progress = 0.0f;
        } else if (selected_ < 0) {
            if (p.hovered) p.progress += dt / DWELL_SECONDS;
            else p.progress = std::max(0.0f, p.progress - dt / 0.6f);
            if (p.progress >= 1.0f) {
                p.progress = 1.0f;
                selected_ = i;
                selectedAt_ = elapsed_;
                newlySelected = i;
                for (int k = 0; k < 70; ++k) {    // confirmation burst
                    Particle* s = ps.emit();
                    if (!s) break;
                    const float ang = ps.random01() * 6.2831853f, sp = 0.15f + ps.random01() * 0.55f;
                    s->pos = p.pos;
                    s->vel = glm::vec2(std::cos(ang) / aspect, std::sin(ang)) * sp;
                    s->drag = 2.5f;
                    s->life = 0.6f + ps.random01() * 0.6f;
                    s->size = 0.012f + ps.random01() * 0.02f;
                    s->kind = k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
                    s->color = glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.4f), 1.0f);
                    s->fadeIn = 0.02f;
                }
            }
        }
        if (selected_ >= 0 && selected_ != i) p.alpha = std::max(0.0f, p.alpha - dt / 0.35f);

        // Motes drifting around each portal, and a sparkle trail while flying.
        if (p.appear > 0.0f && p.alpha > 0.0f) {
            const float rate = p.appear < 1.0f ? 60.0f : 9.0f + 12.0f * p.hover;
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
                s->color = glm::vec4(glm::mix(p.rim, p.accent, ps.random01()), 0.9f * p.alpha);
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
    glUniform1f(u_.locked, p.locked ? 1.0f : 0.0f);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void PortalManager::render(Ui& ui, float aspect, float time) {
    (void)aspect;
    const float s = ui.scale();
    const float H = ui.size().y;
    // Header.
    const float headerA = std::clamp((elapsed_ - 0.4f) / 0.6f, 0.0f, 1.0f) * (selected_ >= 0 ? 0.0f : 1.0f);
    if (headerA > 0.0f) {
        TextStyle title;
        title.color = glm::vec4(1.0f, 0.93f, 0.74f, headerA);
        title.glow = glm::vec4(1.0f, 0.72f, 0.30f, 0.55f * headerA);
        title.glowWidth = 8.0f * s;
        title.shadow.a *= headerA;
        title.tracking = 0.04f;
        ui.text(Font::Title, "Choose Your Wish", ui.size() * glm::vec2(0.5f, 0.085f), 40.0f * s, Align::Center, title);
        TextStyle sub;
        sub.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.78f * headerA);
        sub.shadow.a *= headerA;
        ui.text(Font::Body, "Hold your hand inside a portal to enter", ui.size() * glm::vec2(0.5f, 0.145f), 18.0f * s,
                Align::Center, sub);
    }
    for (int i = 0; i < 3; ++i) {
        const Portal& p = portals_[i];
        if (p.appear <= 0.0f || p.alpha <= 0.0f) continue;
        const glm::vec2 c = ui.uvToPx(p.pos);
        const float rPx = p.radius * H;
        float flash = 0.0f;
        if (selected_ == i) flash = std::exp(-(elapsed_ - selectedAt_) * 5.0f);
        // A soft light pool behind the portal.
        ui.glow(c, rPx * 2.6f, glm::vec4(p.rim, 0.22f * p.alpha * (0.7f + 0.6f * p.hover)));
        drawPortal(ui, p, c, rPx, time + float(i) * 7.3f, flash, p.alpha);

        // Dwell progress arc with a glowing head.
        if (!p.locked && p.progress > 0.0f) {
            const float ringR = rPx * 1.42f;
            ui.ring(c, ringR, 5.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.18f * p.alpha), 0.0f);
            ui.ring(c, ringR, 6.0f * s, glm::vec4(glm::mix(p.rim, glm::vec3(1.0f), 0.35f), p.alpha), 10.0f * s, 0.0f,
                    p.progress);
            const float a = p.progress * 6.2831853f;
            ui.glow(c + glm::vec2(std::sin(a), -std::cos(a)) * ringR, 22.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.9f * p.alpha));
        }
        if (p.locked) {
            const float shake = p.lockedHover > 0.0f ? std::sin(p.lockedHover * 38.0f) * std::exp(-p.lockedHover * 3.0f) : 0.0f;
            ui.icon(Icon::Lock, c + glm::vec2(shake * 8.0f * s, 0.0f), rPx * 0.30f,
                    glm::vec4(0.88f, 0.95f, 1.0f, 0.92f * p.appear), 10.0f * s);
        }
        // Labels.
        const float la = std::clamp((p.appear - 0.6f) / 0.4f, 0.0f, 1.0f) * p.alpha;
        if (la > 0.0f) {
            const glm::vec2 labelPos = c + glm::vec2(0.0f, rPx * 1.62f + 6.0f * s);
            TextStyle t;
            t.color = glm::vec4(glm::mix(glm::vec3(1.0f), p.rim, 0.25f), la);
            t.glow = glm::vec4(p.rim, (0.35f + 0.45f * p.hover) * la);
            t.glowWidth = 7.0f * s;
            t.shadow.a *= la;
            ui.text(Font::Title, p.title, labelPos, (24.0f + 3.0f * p.hover) * s, Align::Center, t);
            TextStyle sub;
            sub.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.72f * la);
            sub.shadow.a *= la;
            std::string line = p.subtitle;
            if (!p.locked && p.hovered) line = "Hold to enter...";
            if (p.locked && p.lockedHover > 0.0f) line = "Coming soon - this wish is still sealed";
            ui.text(Font::Body, line, labelPos + glm::vec2(0.0f, 28.0f * s), 16.0f * s, Align::Center, sub);
        }
    }
}

void PortalManager::renderZoom(Ui& ui, float aspect, float time, float t) {
    (void)aspect;
    if (selected_ < 0) return;
    const Portal& p = portals_[selected_];
    const glm::vec2 screen = ui.size();
    const float pulse = 1.0f + 0.12f * std::sin(std::min(t / 0.35f, 1.0f) * 3.14159f);
    const float grow = std::clamp((t - 0.30f) / (ZOOM_SECONDS - 0.30f), 0.0f, 1.0f);
    const float diag = glm::length(screen);
    const float rPx = p.radius * screen.y * pulse + diag * 1.1f * grow * grow * grow;
    const glm::vec2 c = glm::mix(ui.uvToPx(p.pos), screen * 0.5f, grow * grow);
    Portal shown = p;
    shown.hover = 1.0f;
    ui.glow(c, rPx * 2.4f, glm::vec4(p.rim, 0.35f));
    drawPortal(ui, shown, c, rPx, time, std::exp(-t * 4.0f) + grow * grow * 0.6f, 1.0f);
}
