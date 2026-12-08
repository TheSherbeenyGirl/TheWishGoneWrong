#include "rich_game.h"

#include "gfx.h"
#include "particles.h"
#include "ui.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
constexpr std::array<int, 5> NOTE_VALUES = {10, 20, 50, 100, 200};
constexpr int MAX_ITEMS = 16;
constexpr float NOTE_ASPECT = 2.2f;

// Money: one instanced quad per note or coin. It spins and flips about its
// vertical axis like paper fluttering; the flip also shades it and shows the
// back. (The pound-note artwork is the existing Egyptian note shader.)
const char* moneyVS = R"(
#version 460 core
layout(location=0) in vec2 corner;          // -1..1
layout(location=1) in vec4 centerHalf;      // centre (NDC), half width, half height
layout(location=2) in vec4 motion;          // spin, flip angle, alpha, note type (10 = coin)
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
    UV=vec2((fx<0.0?-corner.x:corner.x)*0.5+0.5,0.5-corner.y*0.5);
    Shade=f; Alpha=motion.z;
}
)";
const char* moneyFS = R"(
#version 460 core
in vec2 UV; in float Shade; in float Alpha; flat in int NoteType; out vec4 Frag;
uniform bool shadowPass;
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
float glyph(int g,vec2 p){
    if(p.x<0.0||p.x>=1.0||p.y<0.0||p.y>=1.0) return 0.0;
    uint bits=FONT[g*7+int(p.y*7.0)];
    return float((bits>>uint(4-int(p.x*5.0)))&1u);
}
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
float tri(vec2 q,vec2 base,float halfW,float hgt){
    float y=(base.y-q.y)/hgt;
    return step(0.0,y)*step(y,1.0)*step(abs(q.x-base.x),halfW*(1.0-y));
}
float mosque(vec2 q,vec2 c,float s){
    float m=step(length((q-c-vec2(0.0,-0.02*s))/vec2(1.0,1.1)),0.16*s)*step(q.y,c.y);
    m=max(m,box(q,c+vec2(0.0,0.06*s),vec2(0.22*s,0.06*s)));
    m=max(m,box(q,c+vec2(0.0,0.11*s),vec2(0.34*s,0.04*s)));
    for(int i=-1;i<=1;i+=2){
        vec2 mc=c+vec2(float(i)*0.30*s,-0.04*s);
        m=max(m,box(q,mc,vec2(0.025*s,0.19*s)));
        m=max(m,tri(q,mc-vec2(0.0,0.19*s),0.035*s,0.08*s));
    }
    m=max(m,box(q,c+vec2(0.0,-0.20*s),vec2(0.006*s,0.04*s)));
    return m;
}
float pyramids(vec2 q,vec2 base,float s){
    return max(max(tri(q,base,0.30*s,0.30*s),tri(q,base+vec2(0.36*s,0.0),0.22*s,0.22*s)),
               tri(q,base+vec2(-0.30*s,0.0),0.16*s,0.16*s));
}
void main(){
    vec4 c;
    bool back=Shade<0.0;
    if(NoteType>=10){
        // Bimetallic Egyptian 1-pound coin: silver centre, gold ring.
        vec2 q=UV*2.0-1.0;
        float r=length(q);
        float aa=fwidth(r)*1.5;
        float a=1.0-smoothstep(1.0-aa,1.0,r);
        if(a<=0.0) discard;
        vec3 col=r>0.66?vec3(0.93,0.73,0.30):vec3(0.82,0.84,0.86);
        float ang=atan(q.y,q.x);
        col*=0.93+0.07*step(0.5,fract(ang/6.2831853*56.0))*step(0.70,r)*step(r,0.92);   // milled ring
        col=mix(col,col*0.62,smoothstep(0.035,0.0,abs(r-0.66)));
        col=mix(col,col*0.70,smoothstep(0.04,0.0,abs(r-0.94)));
        col*=0.86+0.22*(1.0-r)+0.10*(-q.y);
        vec2 cell=(q-vec2(-0.20,-0.42))/vec2(0.40,0.70);
        float ink=glyph(back?11:1,cell);
        float shadowInk=glyph(back?11:1,cell-vec2(0.04,0.03));
        col=mix(col,col*0.6,shadowInk*(1.0-ink)*0.8);
        col=mix(col,min(col*1.22+0.06,vec3(1.0)),ink);
        if(!back) col=mix(col,col*0.65,word(q,vec2(-0.26,0.37),0.17,14,15,16));
        c=vec4(col,a);
    }else{
        const int VALUE[5]=int[](10,20,50,100,200);
        const vec3 TINT[5]=vec3[](vec3(0.86,0.36,0.34),vec3(0.30,0.62,0.40),vec3(0.80,0.50,0.26),
                                  vec3(0.28,0.48,0.74),vec3(0.52,0.56,0.28));
        int type=clamp(NoteType,0,4);
        vec3 tint=TINT[type];
        vec2 q=vec2(UV.x*NOTE_ASPECT,UV.y);
        vec3 paper=mix(vec3(0.97,0.95,0.88),tint,0.30);
        vec3 ink=tint*0.45;
        vec2 rc=vec2(back?0.6:1.55,0.5);
        float r=length(q-rc), a=atan(q.y-rc.y,q.x-rc.x);
        float lines=abs(sin(r*70.0+sin(a*8.0)*2.5));
        paper=mix(paper,mix(paper,tint,0.6),smoothstep(0.25,0.0,lines)*0.35);
        float waves=abs(sin(q.y*55.0+sin(q.x*9.0)*3.0));
        paper=mix(paper,tint*0.9,smoothstep(0.12,0.0,waves)*0.18);
        float e=min(min(q.x,NOTE_ASPECT-q.x),min(q.y,1.0-q.y));
        paper=mix(paper,ink,step(e,0.035)*0.85);
        paper=mix(paper,ink,step(abs(e-0.06),0.006)*0.7);
        vec2 wc=vec2(back?1.75:0.42,0.5);
        float oval=length((q-wc)/vec2(0.26,0.34));
        paper=mix(paper,vec3(0.98,0.97,0.93),smoothstep(1.0,0.9,oval)*0.75);
        paper=mix(paper,ink,smoothstep(0.03,0.0,abs(oval-1.0))*0.6);
        paper=mix(paper,vec3(0.35,0.35,0.38),step(abs(q.x-(back?1.38:0.82)),0.012)*step(0.5,fract(q.y*9.0))*0.8);
        int v=VALUE[type];
        float digitsW=(v>=100?3.0:2.0)*1.25*5.0/7.0;
        float txt=0.0, art=0.0;
        if(!back){
            art=mosque(q,vec2(1.30,0.50),0.95);
            txt=max(txt,number(q,vec2(0.12,0.10),0.16,v,false));
            txt=max(txt,number(q,vec2(NOTE_ASPECT-0.10-0.22*digitsW,0.68),0.22,v,false));
            txt=max(txt,word(q,vec2(0.12,0.78),0.11,14,15,16));
        }else{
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

const char* propVS = R"(
#version 460 core
layout(location=0) in vec2 corner;
uniform vec2 screen, center; uniform float size;
out vec2 Local;
void main(){
    Local=corner*size*1.25;
    vec2 p=center+Local;
    gl_Position=vec4(p.x/screen.x*2.0-1.0,1.0-p.y/screen.y*2.0,0.0,1.0);
}
)";
// Treasure chest (kind 0) and leather wallet (kind 1), drawn with SDFs.
const char* propFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform float size, open, fill, highlight, time; uniform int kind;
float sdRoundBox(vec2 p,vec2 b,float r){ vec2 q=abs(p)-b+r; return length(max(q,0.0))+min(max(q.x,q.y),0.0)-r; }
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
vec4 over(vec4 d,vec4 s){ return s+d*(1.0-s.a); }
float aa;
vec4 layer(vec4 dst,vec3 c,float d){ float a=clamp(0.5-d/aa,0.0,1.0); return over(dst,vec4(c*a,a)); }
void main(){
    vec2 p=Local/size; p.y=-p.y;
    aa=1.6/size;
    float sh=length((p-vec2(0.0,-0.80))/vec2(0.95,0.15));
    vec4 col=vec4(0.0,0.0,0.0,(1.0-smoothstep(0.5,1.0,sh))*0.5);
    vec3 gold=vec3(0.98,0.74,0.27);
    float shape;
    if(kind==0){
        vec2 bp=p-vec2(0.0,-0.30);
        float body=sdRoundBox(bp,vec2(0.86,0.44),0.07);
        float lift=open*0.30;
        // Treasure glow inside the open chest.
        if(open>0.01){
            float heap=length((p-vec2(0.0,0.14))/vec2(0.78,0.10+0.12*fill))-1.0;
            vec3 coins=gold*(0.9+0.4*hash(floor(p*22.0)))+vec3(0.3,0.25,0.1)*open;
            col=layer(col,coins,heap*0.1);
            col.rgb+=gold*exp(-max(heap,0.0)*3.0)*open*0.6;
        }
        vec3 wood=mix(vec3(0.30,0.15,0.06),vec3(0.58,0.32,0.13),smoothstep(-0.45,0.4,bp.y));
        wood*=0.86+0.14*sin(bp.y*40.0+sin(bp.x*7.0));
        wood*=1.0-0.35*smoothstep(0.03,0.0,abs(fract(bp.y*2.4+0.5)-0.5)-0.46);
        col=layer(col,wood,body);
        for(int i=-1;i<=1;i+=2){
            float band=sdRoundBox(bp-vec2(float(i)*0.56,0.0),vec2(0.07,0.45),0.02);
            col=layer(col,gold*(0.75+0.35*smoothstep(-0.4,0.4,bp.y)),band);
        }
        col=layer(col,gold*0.85,abs(body)-0.035);
        // Lid: a half dome that lifts and tilts back when the chest opens.
        vec2 lc=vec2(0.0,0.14+lift);
        vec2 lp=(p-lc)/vec2(1.0,1.0-open*0.45);
        float lid=max(length(lp/vec2(0.90,0.46))-1.0,-lp.y)*0.46;
        vec3 lidWood=mix(vec3(0.36,0.18,0.07),vec3(0.66,0.38,0.15),smoothstep(0.0,0.45,lp.y));
        lidWood*=0.88+0.12*sin(lp.x*30.0);
        col=layer(col,lidWood,lid);
        for(int i=-1;i<=1;i+=2) col=layer(col,gold*0.9,max(lid,abs(lp.x-float(i)*0.56)-0.07));
        col=layer(col,gold,max(abs(lid+0.02)-0.03,-lp.y-0.01));
        float plate=sdRoundBox(p-vec2(0.0,0.02),vec2(0.13,0.15),0.04);
        col=layer(col,gold*1.05,plate);
        col=layer(col,vec3(0.12,0.06,0.02),length(p-vec2(0.0,0.05))-0.035);
        shape=min(body,lid);
    }else{
        vec2 bp=p-vec2(0.0,-0.15);
        float body=sdRoundBox(bp,vec2(0.88,0.56),0.18);
        // Notes peeking out of the top as the wallet fills.
        for(int i=0;i<3;i++){
            float fi=float(i);
            float h=0.06+fill*0.34*(1.0-fi*0.2);
            vec2 np=p-vec2(-0.42+fi*0.42,0.40+h*0.5);
            float ang=(fi-1.0)*0.12;
            np=mat2(cos(ang),-sin(ang),sin(ang),cos(ang))*np;
            float note=sdRoundBox(np,vec2(0.30,h*0.5+0.02),0.02);
            vec3 nc=i==0?vec3(0.45,0.70,0.48):(i==1?vec3(0.55,0.68,0.85):vec3(0.88,0.62,0.55));
            col=layer(col,nc*(0.85+0.15*sin(np.y*60.0)),note);
        }
        vec3 leather=mix(vec3(0.20,0.10,0.05),vec3(0.46,0.24,0.12),smoothstep(-0.6,0.5,bp.y));
        leather*=0.9+0.1*hash(floor(p*40.0));
        col=layer(col,leather,body);
        float stitch=abs(sdRoundBox(bp,vec2(0.79,0.47),0.12))-0.012;
        float ang=atan(bp.y,bp.x);
        col=layer(col,vec3(0.92,0.80,0.55),max(stitch,(step(0.5,fract(ang*14.0))-0.5)*0.05));
        float flap=min(sdRoundBox(bp-vec2(0.0,0.30),vec2(0.88,0.26),0.16),length(bp-vec2(0.0,0.08))-0.20);
        flap=max(flap,body);
        vec3 flapCol=leather*1.18+vec3(0.03,0.015,0.0);
        col=layer(col,flapCol,flap);
        col=layer(col,vec3(0.10,0.05,0.02),abs(flap)-0.012);
        col=layer(col,gold,length(bp-vec2(0.0,0.08))-0.075);
        shape=body;
    }
    col.rgb+=gold*highlight*exp(-max(shape,0.0)*7.0)*0.75*step(0.0,shape);
    Frag=col;
}
)";
}  // namespace

float RichRichGame::rand01() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return float(rng_ & 0xFFFFFFu) / float(0x1000000);
}

bool RichRichGame::initGL() {
    moneyProgram_ = gfx::makeProgram(moneyVS, moneyFS);
    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &moneyVao_);
    glBindVertexArray(moneyVao_);
    glGenBuffers(1, &moneyQuadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, moneyQuadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glGenBuffers(1, &moneyInstanceVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, moneyInstanceVbo_);
    glBufferData(GL_ARRAY_BUFFER, MAX_ITEMS * 8 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), nullptr);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 8 * sizeof(float), reinterpret_cast<void*>(4 * sizeof(float)));
    glVertexAttribDivisor(2, 1);

    propProgram_ = gfx::makeProgram(propVS, propFS);
    glGenVertexArrays(1, &propVao_);
    glBindVertexArray(propVao_);
    glGenBuffers(1, &propVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, propVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindVertexArray(0);

    items_.reserve(MAX_ITEMS);
    queue_.reserve(TOTAL_ITEMS);
    instance_.reserve(MAX_ITEMS * 8);
    drawList_.reserve(MAX_ITEMS);
    floaters_.reserve(32);
    return moneyProgram_ && propProgram_;
}

void RichRichGame::destroyGL() {
    for (GLuint p : {moneyProgram_, propProgram_}) if (p) glDeleteProgram(p);
    glDeleteVertexArrays(1, &moneyVao_);
    glDeleteBuffers(1, &moneyQuadVbo_);
    glDeleteBuffers(1, &moneyInstanceVbo_);
    glDeleteVertexArrays(1, &propVao_);
    glDeleteBuffers(1, &propVbo_);
    moneyProgram_ = propProgram_ = moneyVao_ = moneyQuadVbo_ = moneyInstanceVbo_ = propVao_ = propVbo_ = 0;
}

void RichRichGame::reset(float aspect) {
    aspect_ = aspect;
    phase_ = Phase::Intro;
    phaseTime_ = 0.0f;
    items_.clear();
    queue_.clear();
    floaters_.clear();
    deposited_ = pounds_ = 0;
    shownPounds_ = playTime_ = spawnTimer_ = celebrate_ = counterPulse_ = 0.0f;
    force_ = {};
    nextTimer_ = cashierPulse_ = 0.0f;
    toastTime_ = 10.0f;
    const float edge = 0.20f / std::max(aspect, 0.5f) + 0.02f;   // keep targets clear of the screen edge
    targets_[0] = Target{};
    targets_[0].pos = {edge + 0.04f, 0.79f};
    targets_[0].radius = 0.105f;
    targets_[0].forCoins = true;
    targets_[1] = Target{};
    targets_[1].pos = {1.0f - edge - 0.04f, 0.79f};
    targets_[1].radius = 0.105f;
    targets_[1].forCoins = false;
    button_.reset();
    button_.center = {0.5f, 0.655f};
    button_.radius = 0.075f;
    button_.dwellSeconds = 1.0f;
    // Six coins and six notes in random order; big notes are rarer.
    for (int i = 0; i < TOTAL_ITEMS; ++i) {
        if (i % 2 == 0) queue_.push_back(-1);
        else {
            const float roll = rand01();
            queue_.push_back(roll < .28f ? 0 : roll < .55f ? 1 : roll < .78f ? 2 : roll < .93f ? 3 : 4);
        }
    }
    for (size_t i = queue_.size(); i > 1; --i) std::swap(queue_[i - 1], queue_[size_t(rand01() * float(i)) % i]);
}

const glm::vec2 RichRichGame::CASHIER{0.5f, 0.50f};

void RichRichGame::startPlaying() {
    if (phase_ == Phase::Playing) return;
    if (phase_ == Phase::Complete) reset(aspect_);
    phase_ = Phase::Playing;
    phaseTime_ = 0.0f;
    nextTimer_ = 0.4f;
    button_.reset();
    events_.push(GameEvent::ButtonConfirm);
}

void RichRichGame::onSnap() { startPlaying(); }

RichRichGame::Item* RichRichGame::current() {
    for (Item& it : items_)
        if (it.active && it.state != ItemState::Depositing) return &it;
    return nullptr;
}

float RichRichGame::handForce(const HandState& hand) const {
    if (!hand.present) return 0.0f;
    if (hand.fist) return 1.0f;
    if (hand.open) return -1.0f;
    return 0.0f;   // in between (a couple of fingers out): no force
}

// A fist that is pulling the money must not count as a swipe home.
bool RichRichGame::blocksSwipe(int hand) const {
    return phase_ == Phase::Playing && hand >= 0 && hand < 2 && force_[hand] > 0.3f;
}

void RichRichGame::toast(const std::string& text) {
    toast_ = text;
    toastTime_ = 0.0f;
}

// The cashier serves the next piece: it rises out of the counter.
void RichRichGame::spawn(float aspect) {
    (void)aspect;
    if (queue_.empty()) return;
    const int kind = queue_.back();
    queue_.pop_back();
    Item it;
    it.active = true;
    it.coin = kind < 0;
    it.noteType = std::max(kind, 0);
    it.value = it.coin ? 1 : NOTE_VALUES[it.noteType];
    it.state = ItemState::Entering;
    it.from = CASHIER + glm::vec2(0.0f, 0.10f);
    it.pos = it.from;
    it.phase = rand01() * 6.28f;
    it.flipSpeed = (rand01() < 0.5f ? -1.0f : 1.0f) * (1.2f + rand01() * 1.0f);
    it.size = it.coin ? 0.040f : 0.042f;
    cashierPulse_ = 1.0f;
    events_.push(GameEvent::RichServe);
    for (Item& slot : items_)
        if (!slot.active) { slot = it; return; }
    if (items_.size() < MAX_ITEMS) items_.push_back(it);
}

void RichRichGame::deposit(Item& item, Target& target, ParticleSystem& ps, float aspect) {
    item.state = ItemState::Depositing;
    item.stateTime = 0.0f;
    item.from = item.pos;
    item.target = &target == &targets_[0] ? 0 : 1;
    for (int k = 0; k < 14; ++k) {
        Particle* s = ps.emit();
        if (!s) break;
        s->pos = item.pos + glm::vec2(ps.randomInDisc(0.02f).x / aspect, ps.randomInDisc(0.02f).y);
        s->vel = glm::vec2(0.0f, -0.05f);
        s->life = 0.4f + ps.random01() * 0.3f;
        s->size = 0.01f + ps.random01() * 0.012f;
        s->kind = ParticleKind::Glow;
        s->color = {1.0f, 0.85f, 0.4f, 0.8f};
    }
}

void RichRichGame::update(float dt, const HandState* hands, size_t handCount, float aspect, float time,
                          ParticleSystem& ps) {
    (void)time;
    dt = std::min(dt, 0.1f);
    aspect_ = aspect;
    phaseTime_ += dt;
    toastTime_ += dt;
    counterPulse_ = std::max(0.0f, counterPulse_ - dt * 2.5f);
    cashierPulse_ = std::max(0.0f, cashierPulse_ - dt * 2.0f);
    shownPounds_ += (float(pounds_) - shownPounds_) * (1.0f - std::exp(-dt * 6.0f));
    for (auto& f : floaters_) f.age += dt;
    floaters_.erase(std::remove_if(floaters_.begin(), floaters_.end(), [](const Floater& f) { return f.age > 1.3f; }),
                    floaters_.end());
    for (Target& t : targets_) {
        t.bounce = std::max(0.0f, t.bounce - dt * 2.2f);
        t.shake = std::max(0.0f, t.shake - dt * 2.0f);
        t.fill += (std::min(1.0f, t.count / 6.0f) - t.fill) * (1.0f - std::exp(-dt * 5.0f));
    }
    // Smoothed force per hand, so a one-frame pose flicker does not jerk the money.
    for (size_t h = 0; h < 2; ++h) {
        const float want = (phase_ == Phase::Playing && h < handCount) ? handForce(hands[h]) : 0.0f;
        force_[h] += (want - force_[h]) * (1.0f - std::exp(-dt * 12.0f));
    }

    if (phase_ != Phase::Playing) {
        if (button_.update(dt, hands, handCount, aspect, phaseTime_ > 0.8f)) startPlaying();
        if (button_.hovered && !buttonWasHovered_ && phaseTime_ > 0.8f) events_.push(GameEvent::ButtonHover);
        buttonWasHovered_ = button_.hovered;
        if (phase_ == Phase::Complete) {
            celebrate_ += dt;
            if (celebrate_ < 2.5f) {   // gold fireworks over the mall
                const int n = int(dt * 90.0f) + 1;
                for (int k = 0; k < n; ++k) {
                    Particle* s = ps.emit();
                    if (!s) break;
                    s->pos = {0.15f + ps.random01() * 0.7f, 1.02f};
                    s->vel = {(ps.random01() - 0.5f) * 0.15f, -0.9f - ps.random01() * 0.6f};
                    s->gravity = 1.1f;
                    s->drag = 0.6f;
                    s->life = 1.2f + ps.random01() * 0.8f;
                    s->size = 0.008f + ps.random01() * 0.014f;
                    s->kind = k % 2 ? ParticleKind::Spark : ParticleKind::Glow;
                    s->color = glm::vec4(glm::mix(glm::vec3(1.0f, 0.75f, 0.25f), glm::vec3(1.0f, 0.95f, 0.7f), ps.random01()), 1.0f);
                }
            }
        }
        if (phase_ == Phase::Intro) return;
    }

    if (phase_ == Phase::Playing) {
        playTime_ += dt;
        // One piece at a time: the next is served once the last one is in.
        if (!current() && !queue_.empty()) {
            nextTimer_ -= dt;
            if (nextTimer_ <= 0.0f) spawn(aspect);
        }
    }

    for (Item& it : items_) {
        if (!it.active) continue;
        it.phase += dt;
        it.stateTime += dt;
        it.cooldown = std::max(0.0f, it.cooldown - dt);
        it.shake = std::max(0.0f, it.shake - dt * 2.5f);
        switch (it.state) {
            case ItemState::Entering: {
                const float u = std::clamp(it.stateTime / 0.55f, 0.0f, 1.0f);
                const float e = 1.0f - (1.0f - u) * (1.0f - u) * (1.0f - u);
                it.pos = glm::mix(it.from, CASHIER, e) + glm::vec2(0.0f, -0.02f * std::sin(u * 3.14159f));
                if (u >= 1.0f) { it.state = ItemState::Live; it.stateTime = 0.0f; it.vel = {0.0f, 0.0f}; }
                break;
            }
            case ItemState::Live: {
                // Hand forces, in aspect-corrected space (x * aspect).
                glm::vec2 acc(0.0f);
                bool held = false;
                for (size_t h = 0; h < std::min<size_t>(handCount, 2); ++h) {
                    if (!hands[h].present || std::abs(force_[h]) < 0.05f) continue;
                    glm::vec2 d((hands[h].palm.x - it.pos.x) * aspect, hands[h].palm.y - it.pos.y);
                    const float dist = glm::length(d);
                    if (dist > FORCE_RADIUS || dist < 1e-4f) continue;
                    const glm::vec2 dir = d / dist;
                    const float fall = 1.0f - dist / FORCE_RADIUS;
                    if (force_[h] > 0.0f) {
                        if (dist < HOLD_RADIUS) {   // in the fist: follow the palm closely
                            held = true;
                            const float k = 90.0f;
                            acc += d * k * force_[h];
                        } else {
                            acc += dir * (1.6f + 2.6f * fall) * force_[h];
                        }
                    } else {
                        acc += dir * (3.2f * fall * fall + 0.4f * fall) * force_[h];   // push: strongest up close
                    }
                }
                glm::vec2 v(it.vel.x * aspect, it.vel.y);
                v += acc * dt;
                v *= std::exp(-(held ? 9.0f : 2.4f) * dt);            // air drag; firm when held
                const float speed = glm::length(v);
                if (speed > 1.4f) v *= 1.4f / speed;
                it.vel = glm::vec2(v.x / aspect, v.y);
                it.pos += it.vel * dt;
                // Soft walls: the money stays on screen and bounces gently.
                const float mx = 0.035f, top = 0.16f, bottom = 0.95f;
                if (it.pos.x < mx) { it.pos.x = mx; it.vel.x = std::abs(it.vel.x) * 0.4f; }
                if (it.pos.x > 1.0f - mx) { it.pos.x = 1.0f - mx; it.vel.x = -std::abs(it.vel.x) * 0.4f; }
                if (it.pos.y < top) { it.pos.y = top; it.vel.y = std::abs(it.vel.y) * 0.4f; }
                if (it.pos.y > bottom) { it.pos.y = bottom; it.vel.y = -std::abs(it.vel.y) * 0.4f; }
                // Reaching a target: the right one takes the money, the wrong
                // one bounces it back with a hint.
                if (it.cooldown <= 0.0f)
                    for (Target& t : targets_) {
                        if (aspectDistance(it.pos, t.pos, aspect) > t.radius * 0.85f) continue;
                        if (t.forCoins == it.coin) deposit(it, t, ps, aspect);
                        else {
                            it.cooldown = 0.8f;
                            it.shake = 1.0f;
                            glm::vec2 away((it.pos.x - t.pos.x) * aspect, it.pos.y - t.pos.y - 0.05f);
                            away = glm::length(away) > 1e-4f ? glm::normalize(away) : glm::vec2(0.0f, -1.0f);
                            it.vel = glm::vec2(away.x / aspect, away.y) * 0.9f;
                            t.shake = 1.0f;
                            toast(it.coin ? "Coins belong in the treasure chest" : "Notes belong in the wallet");
                            events_.push(GameEvent::RichWrong);
                        }
                        break;
                    }
                break;
            }
            case ItemState::Depositing: {
                const float u = std::clamp(it.stateTime / 0.35f, 0.0f, 1.0f);
                const Target& t = targets_[it.target];
                const glm::vec2 ctrl = glm::mix(it.from, t.pos, 0.5f) - glm::vec2(0.0f, 0.06f);
                it.pos = (1 - u) * (1 - u) * it.from + 2 * (1 - u) * u * ctrl + u * u * (t.pos - glm::vec2(0.0f, 0.02f));
                if (u >= 1.0f) {
                    it.active = false;
                    Target& tt = targets_[it.target];
                    ++tt.count;
                    tt.bounce = 1.0f;
                    ++deposited_;
                    pounds_ += it.value;
                    events_.push(it.coin ? GameEvent::RichCoin : GameEvent::RichCash);
                    if (deposited_ == TOTAL_ITEMS / 2) events_.push(GameEvent::RichHalfway);
                    counterPulse_ = 1.0f;
                    nextTimer_ = 0.6f;
                    floaters_.push_back({t.pos - glm::vec2(0.0f, 0.13f), "+" + std::to_string(it.value) + " EGP", 0.0f,
                                         {1.0f, 0.88f, 0.45f}});
                    for (int k = 0; k < 40; ++k) {
                        Particle* s = ps.emit();
                        if (!s) break;
                        const float a = -1.5708f + (ps.random01() - 0.5f) * 2.4f, sp = 0.3f + ps.random01() * 0.6f;
                        s->pos = t.pos - glm::vec2(0.0f, 0.03f);
                        s->vel = {std::cos(a) * sp / aspect, std::sin(a) * sp};
                        s->gravity = 1.2f;
                        s->drag = 1.0f;
                        s->life = 0.6f + ps.random01() * 0.5f;
                        s->size = 0.008f + ps.random01() * 0.012f;
                        s->kind = k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
                        s->color = {1.0f, 0.8f + 0.2f * ps.random01(), 0.35f, 1.0f};
                        s->fadeIn = 0.02f;
                    }
                }
                break;
            }
        }
    }
    // The right target glows while its kind of money is in play.
    const Item* live = nullptr;
    for (const Item& it : items_)
        if (it.active && it.state != ItemState::Depositing) live = &it;
    for (Target& t : targets_) {
        const bool wanted = live && live->coin == t.forCoins;
        t.highlight += ((wanted ? 1.0f : 0.0f) - t.highlight) * (1.0f - std::exp(-dt * 8.0f));
    }

    if (phase_ == Phase::Playing && deposited_ >= TOTAL_ITEMS) {
        phase_ = Phase::Complete;
        events_.push(GameEvent::RichVictory);
        phaseTime_ = 0.0f;
        celebrate_ = 0.0f;
        button_.reset();
        button_.center = {0.5f, 0.655f};
    }
}

void RichRichGame::drawMoney(const std::vector<const Item*>& list, float aspect, float time, bool glowing, Ui& ui) {
    (void)time;
    if (list.empty()) return;
    if (glowing)
        for (const Item* it : list)
            ui.glow(ui.uvToPx(it->pos), it->size * ui.size().y * 3.2f, glm::vec4(1.0f, 0.82f, 0.35f, 0.55f));
    instance_.clear();
    for (const Item* it : list) {
        float scale = 1.0f, alpha = std::clamp((it->pos.y + 0.08f) / 0.08f, 0.0f, 1.0f);
        if (it->state == ItemState::Depositing) {
            const float u = std::clamp(it->stateTime / 0.35f, 0.0f, 1.0f);
            scale = 1.0f - 0.65f * u * u;
        }
        const float halfH = it->size * 2.0f * scale;   // NDC units
        const float halfW = it->coin ? halfH : halfH * NOTE_ASPECT;
        const float spin = it->coin ? 0.0f : 0.35f * std::sin(it->phase * 1.7f);
        const float flip = it->phase * it->flipSpeed;
        instance_.insert(instance_.end(), {it->pos.x * 2.0f - 1.0f, 1.0f - it->pos.y * 2.0f, halfW, halfH, spin, flip,
                                           alpha, it->coin ? 10.0f : float(it->noteType)});
    }
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(moneyProgram_);
    glUniform1f(glGetUniformLocation(moneyProgram_, "aspect"), aspect);
    glBindVertexArray(moneyVao_);
    glBindBuffer(GL_ARRAY_BUFFER, moneyInstanceVbo_);
    glBufferData(GL_ARRAY_BUFFER, MAX_ITEMS * 8 * sizeof(float), nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(instance_.size() * sizeof(float)), instance_.data());
    for (int shadow = 1; shadow >= 0; --shadow) {
        glUniform1i(glGetUniformLocation(moneyProgram_, "shadowPass"), shadow);
        glUniform2f(glGetUniformLocation(moneyProgram_, "shadowOffset"), shadow ? .010f : 0.0f, shadow ? -.018f : 0.0f);
        glDrawArraysInstanced(GL_TRIANGLES, 0, 6, GLsizei(instance_.size() / 8));
    }
    glBindVertexArray(0);
    gfx::blendPremultiplied();
}

void RichRichGame::drawTarget(Ui& ui, const Target& t, float time, bool wanted) {
    const float s = ui.scale();
    const float H = ui.size().y;
    const float shake = std::sin(t.shake * 40.0f) * t.shake * 10.0f * s;
    const float bounce = 1.0f + 0.18f * t.bounce * std::sin(t.bounce * 9.0f);
    const glm::vec2 c = ui.uvToPx(t.pos) + glm::vec2(shake, 0.0f);
    const float rPx = t.radius * H;
    // Receptacle: a glowing pool with a slowly turning dashed ring.
    const glm::vec3 tone = t.forCoins ? glm::vec3(1.0f, 0.78f, 0.3f) : glm::vec3(0.55f, 1.0f, 0.65f);
    const glm::vec3 col = glm::mix(tone, glm::vec3(1.0f, 0.3f, 0.25f), t.shake);
    ui.glow(c, rPx * (1.9f + 0.4f * t.highlight), glm::vec4(col, 0.25f + 0.45f * t.highlight + 0.3f * t.bounce));
    for (int k = 0; k < 3; ++k)
        ui.ring(c, rPx * 1.08f, 3.0f * s, glm::vec4(col, 0.45f + 0.4f * t.highlight), 6.0f * s,
                time * 0.12f + float(k) / 3.0f, 0.22f);
    glUseProgram(propProgram_);
    glUniform2fv(glGetUniformLocation(propProgram_, "screen"), 1, glm::value_ptr(ui.size()));
    glUniform2fv(glGetUniformLocation(propProgram_, "center"), 1, glm::value_ptr(c));
    glUniform1f(glGetUniformLocation(propProgram_, "size"), rPx * 0.85f * bounce);
    glUniform1f(glGetUniformLocation(propProgram_, "open"), std::max(t.highlight, t.bounce));
    glUniform1f(glGetUniformLocation(propProgram_, "fill"), t.fill);
    glUniform1f(glGetUniformLocation(propProgram_, "highlight"), t.highlight);
    glUniform1f(glGetUniformLocation(propProgram_, "time"), time);
    glUniform1i(glGetUniformLocation(propProgram_, "kind"), t.forCoins ? 0 : 1);
    gfx::blendPremultiplied();
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(propVao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
    // Name plate: dark lettering on light gold, readable over the bright mall.
    const char* name = t.forCoins ? "TREASURE CHEST" : "WALLET";
    const char* kind = t.forCoins ? "coins" : "notes";
    const glm::vec2 plate = c + glm::vec2(0.0f, rPx * 1.25f + 8.0f * s);
    const float plateHalfW = std::max(ui.measure(Font::Bold, name, 16.0f * s), 60.0f * s) * 0.5f + 18.0f * s;
    PanelStyle pl;
    pl.top = glm::vec4(1.0f, 0.95f, 0.80f, 0.96f);
    pl.bottom = glm::vec4(0.95f, 0.82f, 0.55f, 0.96f);
    pl.border = glm::vec4(glm::mix(glm::vec3(0.55f, 0.36f, 0.08f), col, 0.4f * t.highlight), 1.0f);
    pl.borderWidth = 1.5f + 1.5f * t.highlight;
    pl.glow = glm::vec4(col, wanted ? 0.6f : 0.0f);
    pl.glowRadius = 10.0f * s;
    pl.shadow = 0.35f;
    ui.panel(plate, glm::vec2(plateHalfW, 21.0f * s), 10.0f * s, pl);
    TextStyle label;
    label.color = glm::vec4(0.22f, 0.11f, 0.02f, 1.0f);
    label.shadow = glm::vec4(1.0f, 1.0f, 1.0f, 0.35f);
    label.shadowOffset = glm::vec2(0.0f, 1.0f);
    label.shadowBlur = 0.0f;
    ui.text(Font::Bold, name, plate + glm::vec2(0.0f, -6.0f * s), 16.0f * s, Align::Center, label);
    TextStyle sub = label;
    sub.color = glm::vec4(0.38f, 0.24f, 0.08f, 1.0f);
    ui.text(Font::Body, kind, plate + glm::vec2(0.0f, 10.0f * s), 12.0f * s, Align::Center, sub);
}

void RichRichGame::drawCashier(Ui& ui, float time) {
    (void)time;
    const float s = ui.scale();
    const glm::vec2 c = ui.uvToPx(CASHIER + glm::vec2(0.0f, 0.105f));
    const float pulse = cashierPulse_;
    // The counter: dark polished wood with a gold trim and a glowing slot.
    ui.glow(c + glm::vec2(0.0f, -14.0f * s), 110.0f * s, glm::vec4(1.0f, 0.78f, 0.35f, 0.18f + 0.35f * pulse));
    PanelStyle body;
    body.top = glm::vec4(0.36f, 0.20f, 0.08f, 0.97f);
    body.bottom = glm::vec4(0.17f, 0.08f, 0.03f, 0.97f);
    body.border = glm::vec4(1.0f, 0.80f, 0.38f, 0.95f);
    body.borderWidth = 2.0f;
    body.glow = glm::vec4(1.0f, 0.75f, 0.3f, 0.25f + 0.4f * pulse);
    body.glowRadius = 12.0f * s;
    body.shadow = 0.5f;
    ui.panel(c, glm::vec2(95.0f, 30.0f) * s, 12.0f * s, body);
    PanelStyle slot;   // the glowing slot the money comes out of
    slot.top = glm::vec4(1.0f, 0.88f, 0.55f, 0.9f);
    slot.bottom = glm::vec4(0.9f, 0.6f, 0.2f, 0.9f);
    slot.border = glm::vec4(0.0f);
    slot.glow = glm::vec4(1.0f, 0.8f, 0.35f, 0.5f + 0.5f * pulse);
    slot.glowRadius = 10.0f * s;
    slot.shadow = 0.0f;
    ui.panel(c + glm::vec2(0.0f, -30.0f * s), glm::vec2(60.0f, 3.5f) * s, 3.5f * s, slot);
    PanelStyle pl;     // name plate with dark lettering, like the targets
    pl.top = glm::vec4(1.0f, 0.95f, 0.80f, 0.97f);
    pl.bottom = glm::vec4(0.95f, 0.82f, 0.55f, 0.97f);
    pl.border = glm::vec4(0.55f, 0.36f, 0.08f, 1.0f);
    pl.borderWidth = 1.5f;
    pl.shadow = 0.0f;
    ui.panel(c + glm::vec2(0.0f, 6.0f * s), glm::vec2(62.0f, 13.0f) * s, 7.0f * s, pl);
    TextStyle name;
    name.color = glm::vec4(0.22f, 0.11f, 0.02f, 1.0f);
    name.shadow = glm::vec4(0.0f);
    name.tracking = 0.12f;
    ui.text(Font::Bold, "CASHIER", c + glm::vec2(0.0f, 6.0f * s), 13.0f * s, Align::Center, name);
    if (phase_ == Phase::Playing) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%d more after this", int(queue_.size()));
        TextStyle sub;
        sub.color = glm::vec4(0.22f, 0.11f, 0.02f, 0.95f);
        sub.shadow = glm::vec4(0.0f);
        PanelStyle tag = pl;
        tag.top.a = tag.bottom.a = 0.88f;
        const glm::vec2 tc = c + glm::vec2(0.0f, 46.0f * s);
        ui.panel(tc, glm::vec2(ui.measure(Font::Body, buf, 12.0f * s) * 0.5f + 12.0f * s, 11.0f * s), 11.0f * s, tag);
        ui.text(Font::Body, buf, tc, 12.0f * s, Align::Center, sub);
    }
}

void RichRichGame::renderBack(Ui& ui, float aspect, float time) {
    (void)aspect;
    for (const Target& t : targets_) drawTarget(ui, t, time, t.highlight > 0.5f);
    drawCashier(ui, time);
}

void RichRichGame::renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time) {
    const float s = ui.scale();
    const glm::vec2 W = ui.size();
    // Force fields: a fist pulls (gold rings flowing in), an open hand pushes
    // (blue ripples flowing out). A beam links the hand to the money it moves.
    const Item* live = nullptr;
    for (const Item& it : items_)
        if (it.active && it.state == ItemState::Live) live = &it;
    if (phase_ == Phase::Playing) {
        for (size_t h = 0; h < std::min<size_t>(handCount, 2); ++h) {
            if (!hands[h].present) continue;
            const float f = force_[h];
            const glm::vec2 c = ui.uvToPx(hands[h].palm);
            const float a = std::min(1.0f, std::abs(f));
            if (a < 0.05f) {
                ui.ring(c, 26.0f * s, 2.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.35f), 0.0f);
                continue;
            }
            const bool pull = f > 0.0f;
            const glm::vec3 col = pull ? glm::vec3(1.0f, 0.78f, 0.30f) : glm::vec3(0.45f, 0.85f, 1.0f);
            const float R = 95.0f * s;
            ui.glow(c, R * 0.8f, glm::vec4(col, 0.30f * a));
            for (int k = 0; k < 3; ++k) {
                float u = std::fmod(time * 1.3f + float(k) / 3.0f, 1.0f);
                if (pull) u = 1.0f - u;   // rings shrink into the fist
                const float fade = std::sin(u * 3.14159f);
                ui.ring(c, R * (0.25f + 0.85f * u), 2.5f * s, glm::vec4(col, 0.7f * fade * a), 6.0f * s);
            }
            if (live) {
                const float dist = aspectDistance(hands[h].palm, live->pos, aspect);
                if (dist < FORCE_RADIUS) {
                    const float k = (1.0f - dist / FORCE_RADIUS) * a;
                    ui.line(c, ui.uvToPx(live->pos), (2.0f + 3.0f * k) * s, glm::vec4(col, 0.75f * k), 10.0f * s);
                }
            }
            const char* word = pull ? "PULL" : "PUSH";   // dark-on-light tag
            PanelStyle tag;
            tag.top = glm::vec4(glm::mix(col, glm::vec3(1.0f), 0.55f), 0.92f * a);
            tag.bottom = glm::vec4(glm::mix(col, glm::vec3(1.0f), 0.25f), 0.92f * a);
            tag.border = glm::vec4(0.0f);
            tag.shadow = 0.3f * a;
            const glm::vec2 tc = c + glm::vec2(0.0f, 62.0f * s);
            ui.panel(tc, glm::vec2(30.0f, 11.0f) * s, 11.0f * s, tag);
            TextStyle tt;
            tt.color = glm::vec4(0.12f, 0.07f, 0.02f, a);
            tt.shadow = glm::vec4(0.0f);
            tt.tracking = 0.1f;
            ui.text(Font::Bold, word, tc, 12.0f * s, Align::Center, tt);
        }
    }
    drawList_.clear();
    for (const Item& it : items_)
        if (it.active) drawList_.push_back(&it);
    for (const Item* it : drawList_)   // the piece in play glows so it reads against the mall
        ui.glow(ui.uvToPx(it->pos), it->size * W.y * 3.4f,
                glm::vec4(glm::mix(glm::vec3(1.0f, 0.85f, 0.45f), glm::vec3(1.0f, 0.3f, 0.25f), it->shake), 0.35f));
    drawMoney(drawList_, aspect, time, false, ui);

    for (const Floater& f : floaters_) {
        const float a = 1.0f - std::clamp((f.age - 0.7f) / 0.6f, 0.0f, 1.0f);
        TextStyle t;
        t.color = glm::vec4(f.color, a);
        t.glow = glm::vec4(1.0f, 0.7f, 0.2f, 0.7f * a);
        t.glowWidth = 6.0f * s;
        t.outline = glm::vec4(0.25f, 0.12f, 0.0f, 0.8f * a);
        t.outlineWidth = 1.5f * s;
        const float pop = 1.0f + 0.4f * std::exp(-f.age * 9.0f);
        ui.text(Font::Bold, f.text, ui.uvToPx(f.pos) - glm::vec2(0.0f, f.age * 50.0f * s), 24.0f * s * pop, Align::Center, t);
    }

    // HUD.
    if (phase_ != Phase::Intro) {
        PanelStyle ps;
        ps.glow = glm::vec4(1.0f, 0.75f, 0.3f, 0.25f);
        const glm::vec2 left(W.x * 0.5f, 52.0f * s);
        ui.panel(left, glm::vec2(190.0f, 34.0f) * s, 16.0f * s, ps);
        TextStyle head;
        head.color = glm::vec4(1.0f, 0.92f, 0.7f, 1.0f);
        ui.text(Font::Bold, "DEPOSITED  " + std::to_string(deposited_) + " / " + std::to_string(TOTAL_ITEMS),
                left + glm::vec2(0.0f, -12.0f * s), 15.0f * s, Align::Center, head);
        const glm::vec2 barHalf(160.0f * s, 6.0f * s);
        const glm::vec2 barC = left + glm::vec2(0.0f, 13.0f * s);
        PanelStyle track;
        track.top = track.bottom = glm::vec4(0.0f, 0.0f, 0.0f, 0.45f);
        track.border = glm::vec4(1.0f, 1.0f, 1.0f, 0.15f);
        track.borderWidth = 1.0f;
        track.shadow = 0.0f;
        ui.panel(barC, barHalf, barHalf.y, track);
        const float frac = float(deposited_) / float(TOTAL_ITEMS);
        if (frac > 0.0f) {
            PanelStyle bar;
            bar.top = glm::vec4(1.0f, 0.90f, 0.50f, 1.0f);
            bar.bottom = glm::vec4(0.95f, 0.62f, 0.15f, 1.0f);
            bar.border = glm::vec4(0.0f);
            bar.glow = glm::vec4(1.0f, 0.75f, 0.3f, 0.6f);
            bar.glowRadius = 8.0f * s;
            bar.shadow = 0.0f;
            const float w = barHalf.x * frac;
            ui.panel(glm::vec2(barC.x - barHalf.x + w, barC.y), glm::vec2(w, barHalf.y), barHalf.y, bar);
        }
        // Money counter (top right) and time.
        const glm::vec2 right(W.x - 120.0f * s, 52.0f * s);
        ui.panel(right, glm::vec2(100.0f, 34.0f) * s, 16.0f * s, ps);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%d EGP", int(std::lround(shownPounds_)));
        TextStyle money;
        money.color = glm::vec4(1.0f, 0.88f, 0.42f, 1.0f);
        money.glow = glm::vec4(1.0f, 0.7f, 0.2f, 0.5f + 0.5f * counterPulse_);
        money.glowWidth = 7.0f * s;
        ui.text(Font::Bold, buf, right + glm::vec2(0.0f, -9.0f * s), (21.0f + 5.0f * counterPulse_) * s, Align::Center, money);
        std::snprintf(buf, sizeof(buf), "TIME %d:%02d", int(playTime_) / 60, int(playTime_) % 60);
        TextStyle small;
        small.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.7f);
        ui.text(Font::Body, buf, right + glm::vec2(0.0f, 17.0f * s), 13.0f * s, Align::Center, small);
    }
    if (toastTime_ < 2.2f) {
        const float a = std::clamp(toastTime_ / 0.15f, 0.0f, 1.0f) * std::clamp((2.2f - toastTime_) / 0.4f, 0.0f, 1.0f);
        PanelStyle ts;
        ts.top = glm::vec4(0.35f, 0.06f, 0.05f, 0.85f * a);
        ts.bottom = glm::vec4(0.20f, 0.03f, 0.03f, 0.88f * a);
        ts.border = glm::vec4(1.0f, 0.5f, 0.4f, 0.6f * a);
        ts.shadow = 0.4f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.24f);
        const float w = ui.measure(Font::Bold, toast_, 17.0f * s) * 0.5f + 26.0f * s;
        ui.panel(c, glm::vec2(w, 22.0f * s), 22.0f * s, ts);
        TextStyle tt;
        tt.color = glm::vec4(1.0f, 0.92f, 0.88f, a);
        ui.text(Font::Bold, toast_, c, 17.0f * s, Align::Center, tt);
    }

    // Start and completion cards.
    if (phase_ != Phase::Playing) {
        const bool intro = phase_ == Phase::Intro;
        const float a = std::clamp(phaseTime_ / 0.5f, 0.0f, 1.0f);
        ui.veil(glm::vec4(0.0f, 0.0f, 0.0f, 0.35f * a), glm::vec4(0.0f, 0.0f, 0.0f, 0.55f * a));
        PanelStyle card;
        card.top = glm::vec4(0.16f, 0.10f, 0.04f, 0.90f * a);
        card.bottom = glm::vec4(0.07f, 0.04f, 0.02f, 0.92f * a);
        card.border = glm::vec4(1.0f, 0.82f, 0.42f, 0.75f * a);
        card.borderWidth = 2.0f;
        card.glow = glm::vec4(1.0f, 0.72f, 0.25f, 0.35f * a);
        card.glowRadius = 24.0f * s;
        card.shadow = 0.5f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.45f);
        ui.panel(c, glm::vec2(330.0f, 250.0f) * s, 26.0f * s, card);
        TextStyle title;
        title.color = glm::vec4(1.0f, 0.90f, 0.55f, a);
        title.glow = glm::vec4(1.0f, 0.65f, 0.15f, 0.7f * a);
        title.glowWidth = 9.0f * s;
        title.tracking = 0.02f;
        TextStyle body;
        body.color = glm::vec4(1.0f, 0.97f, 0.92f, 0.92f * a);
        body.shadow.a *= a;
        TextStyle dim = body;
        dim.color.a = 0.7f * a;
        if (intro) {
            ui.text(Font::Title, "RICH RICH", c + glm::vec2(0.0f, -200.0f * s), 36.0f * s, Align::Center, title);
            const float rowX = c.x - 250.0f * s;
            const float y0 = c.y - 140.0f * s;
            const float gap = 44.0f * s;
            ui.icon(Icon::Star, glm::vec2(rowX + 20.0f * s, y0), 15.0f * s, glm::vec4(1.0f, 0.85f, 0.45f, a), 6.0f * s);
            ui.text(Font::Body, "The cashier hands out money one piece at a time", glm::vec2(rowX + 50.0f * s, y0),
                    17.0f * s, Align::Left, body);
            ui.disc(glm::vec2(rowX + 20.0f * s, y0 + gap), 13.0f * s, glm::vec4(1.0f, 0.85f, 0.4f, a),
                    glm::vec4(1.0f, 0.65f, 0.2f, a), glm::vec4(0.0f), 0.0f, 10.0f * s, glm::vec4(1.0f, 0.75f, 0.3f, 0.6f * a));
            ui.text(Font::Body, "Make a FIST to pull it toward your hand", glm::vec2(rowX + 50.0f * s, y0 + gap), 17.0f * s,
                    Align::Left, body);
            ui.ring(glm::vec2(rowX + 20.0f * s, y0 + 2.0f * gap), 12.0f * s, 3.0f * s, glm::vec4(0.5f, 0.85f, 1.0f, a), 8.0f * s);
            ui.text(Font::Body, "OPEN your hand to push it away", glm::vec2(rowX + 50.0f * s, y0 + 2.0f * gap), 17.0f * s,
                    Align::Left, body);
            ui.disc(glm::vec2(rowX + 20.0f * s, y0 + 3.0f * gap), 13.0f * s, glm::vec4(0.82f, 0.84f, 0.86f, a),
                    glm::vec4(0.93f, 0.73f, 0.30f, a), glm::vec4(0.6f, 0.45f, 0.15f, a), 3.0f * s);
            ui.text(Font::Body, "Coins go into the treasure chest", glm::vec2(rowX + 50.0f * s, y0 + 3.0f * gap), 17.0f * s,
                    Align::Left, body);
            PanelStyle note;
            note.top = glm::vec4(0.55f, 0.78f, 0.58f, a);
            note.bottom = glm::vec4(0.35f, 0.6f, 0.4f, a);
            note.border = glm::vec4(0.2f, 0.4f, 0.25f, a);
            note.shadow = 0.0f;
            ui.panel(glm::vec2(rowX + 20.0f * s, y0 + 4.0f * gap), glm::vec2(19.0f, 10.0f) * s, 2.0f * s, note);
            ui.text(Font::Body, "Notes go into the wallet", glm::vec2(rowX + 50.0f * s, y0 + 4.0f * gap), 17.0f * s,
                    Align::Left, body);
        } else {
            ui.text(Font::Title, "Rich Rich!", c + glm::vec2(0.0f, -190.0f * s), 46.0f * s, Align::Center, title);
            char buf[96];
            std::snprintf(buf, sizeof(buf), "%d EGP collected", pounds_);
            TextStyle big = title;
            big.color = glm::vec4(1.0f, 0.97f, 0.85f, a);
            ui.text(Font::Bold, buf, c + glm::vec2(0.0f, -125.0f * s), 28.0f * s, Align::Center, big);
            std::snprintf(buf, sizeof(buf), "All %d coins and notes deposited in %d:%02d", TOTAL_ITEMS, int(playTime_) / 60,
                          int(playTime_) % 60);
            ui.text(Font::Body, buf, c + glm::vec2(0.0f, -82.0f * s), 17.0f * s, Align::Center, body);
            ui.text(Font::Body, "Swipe up to return to the portals", c + glm::vec2(0.0f, -48.0f * s), 16.0f * s,
                    Align::Center, dim);
        }
        // Start / replay button: rest a hand on it, or snap.
        const glm::vec2 bc = ui.uvToPx(button_.center);
        const float br = button_.radius * W.y;
        const float pulse = 1.0f + 0.04f * std::sin(time * 4.0f);
        ui.disc(bc, br * pulse * (1.0f + 0.08f * button_.hover), glm::vec4(1.0f, 0.86f, 0.45f, a),
                glm::vec4(0.85f, 0.52f, 0.12f, a), glm::vec4(1.0f, 0.95f, 0.75f, a), 2.0f * s, 16.0f * s,
                glm::vec4(1.0f, 0.7f, 0.25f, (0.5f + 0.5f * button_.hover) * a));
        ui.ring(bc, br * 1.25f, 5.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.2f * a));
        ui.ring(bc, br * 1.25f, 6.0f * s, glm::vec4(1.0f, 0.95f, 0.7f, a), 10.0f * s, 0.0f, button_.progress);
        TextStyle btn;
        btn.color = glm::vec4(0.25f, 0.12f, 0.0f, a);
        btn.shadow = glm::vec4(1.0f, 1.0f, 1.0f, 0.3f * a);
        btn.shadowOffset = glm::vec2(0.0f, 1.0f);
        ui.text(Font::Bold, intro ? "START" : "AGAIN", bc, 17.0f * s, Align::Center, btn);
        ui.text(Font::Body, "Hold your hand here or snap", bc + glm::vec2(0.0f, br * 1.25f + 22.0f * s), 15.0f * s,
                Align::Center, dim);
    }
}
