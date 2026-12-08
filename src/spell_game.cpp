#include "spell_game.h"

#include "gfx.h"
#include "particles.h"
#include "ui.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
struct Seg { float ax, ay, bx, by; };
struct GlyphDef { const char* name; int count; Seg segs[4]; glm::vec3 color; };
// Elder Futhark runes as line segments in [-1,1] (y up).
const GlyphDef GLYPHS[FinalTreatGame::GLYPH_COUNT] = {
    {"FEHU", 3, {{-0.3f, -1, -0.3f, 1}, {-0.3f, 0.25f, 0.45f, 0.75f}, {-0.3f, -0.25f, 0.45f, 0.25f}}, {1.0f, 0.62f, 0.95f}},
    {"URUZ", 3, {{-0.45f, -1, -0.45f, 1}, {-0.45f, 1, 0.45f, 0.45f}, {0.45f, 0.45f, 0.45f, -1}}, {0.70f, 0.60f, 1.0f}},
    {"THURISAZ", 3, {{-0.3f, -1, -0.3f, 1}, {-0.3f, 0.5f, 0.4f, 0.0f}, {0.4f, 0.0f, -0.3f, -0.5f}}, {0.95f, 0.50f, 1.0f}},
    {"ANSUZ", 3, {{-0.3f, -1, -0.3f, 1}, {-0.3f, 1, 0.45f, 0.55f}, {-0.3f, 0.45f, 0.45f, 0.0f}}, {0.62f, 0.78f, 1.0f}},
    {"RAIDHO", 4, {{-0.35f, -1, -0.35f, 1}, {-0.35f, 1, 0.4f, 0.6f}, {0.4f, 0.6f, -0.35f, 0.15f}, {-0.35f, 0.15f, 0.45f, -1}},
     {1.0f, 0.70f, 0.80f}},
    {"KENAZ", 2, {{0.4f, 0.8f, -0.4f, 0.0f}, {-0.4f, 0.0f, 0.4f, -0.8f}}, {1.0f, 0.78f, 0.55f}},
    {"GEBO", 2, {{-0.6f, -0.9f, 0.6f, 0.9f}, {-0.6f, 0.9f, 0.6f, -0.9f}}, {0.85f, 0.55f, 1.0f}},
    {"ALGIZ", 3, {{0, -1, 0, 1}, {0, 0.2f, -0.6f, 0.9f}, {0, 0.2f, 0.6f, 0.9f}}, {0.55f, 0.90f, 1.0f}},
    {"SOWILO", 3, {{0.4f, 0.9f, -0.4f, 0.3f}, {-0.4f, 0.3f, 0.4f, -0.3f}, {0.4f, -0.3f, -0.4f, -0.9f}}, {1.0f, 0.90f, 0.55f}},
    {"TIWAZ", 3, {{0, -1, 0, 1}, {0, 1, -0.55f, 0.45f}, {0, 1, 0.55f, 0.45f}}, {0.78f, 0.70f, 1.0f}},
};
const char* SPELL_NAMES[FinalTreatGame::ROUNDS] = {"Mared's name", "The signatures", "The official seal"};
const int SPELL_LENGTH[FinalTreatGame::ROUNDS] = {3, 4, 5};
const int DECOYS[FinalTreatGame::ROUNDS] = {3, 3, 2};
constexpr float SLOT_RADIUS = 0.058f;
constexpr float RUNE_RADIUS = 0.050f;

const char* quadVS = R"(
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
// A rune: a polished dark stone with the glyph carved in glowing light.
const char* runeFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform vec4 segs[4]; uniform int segCount;
uniform vec3 color; uniform float glow, stone, alpha, time, radius;
float sdSeg(vec2 p,vec2 a,vec2 b){ vec2 pa=p-a,ba=b-a; return length(pa-ba*clamp(dot(pa,ba)/dot(ba,ba),0.0,1.0)); }
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
vec4 over(vec4 d,vec4 s){ return s+d*(1.0-s.a); }
void main(){
    vec2 p=Local/radius;
    float r=length(p);
    vec4 col=vec4(0.0);
    if(stone>0.0){
        float dpx=(r-1.0)*radius;
        float a=clamp(0.5-dpx,0.0,1.0)*stone;
        vec3 sc=mix(vec3(0.20,0.12,0.30),vec3(0.05,0.02,0.10),smoothstep(-0.6,1.0,p.y+p.x*0.3));
        sc*=0.9+0.1*hash(floor(p*9.0));
        sc+=color*0.18*glow;
        col=over(col,vec4(sc*a,a));
        col.rgb+=color*exp(-abs(dpx)/3.0)*(0.45+0.6*glow)*stone;
        col.rgb+=vec3(1.0)*0.12*smoothstep(0.5,0.0,length(p-vec2(-0.35,-0.4)))*stone;   // specular sheen
    }
    vec2 q=p/0.60; q.y=-q.y;
    float d=1e3;
    for(int i=0;i<4;i++) if(i<segCount) d=min(d,sdSeg(q,segs[i].xy,segs[i].zw));
    float dpx=d*0.60*radius;
    float w=radius*0.075;
    float line=clamp(0.5-(dpx-w),0.0,1.0);
    float pulse=0.85+0.15*sin(time*3.0);
    float halo=exp(-max(dpx-w,0.0)/(radius*0.14))*(0.30+glow*1.1)*pulse;
    col.rgb+=color*halo;
    vec3 lc=mix(color,vec3(1.0),0.35+0.45*glow);
    col=over(col,vec4(lc*line,line));
    Frag=col*alpha;
}
)";
// Violet arcane veil over the camera, with drifting nebula, twinkling stars
// and a large rotating magic circle under the spell row.
const char* backdropFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform vec2 screen, circleCenter; uniform float time, circleRadius, castLevel, fade;
const float TAU=6.28318530718;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
float noise(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){ float v=0.0,a=0.5; for(int i=0;i<5;++i){ v+=a*noise(p); p=p*2.02+vec2(1.7,9.2); a*=0.5; } return v; }
void main(){
    vec2 px=Local+screen*0.5;
    vec2 uv=px/screen.y;
    float y=px.y/screen.y;
    float neb=fbm(uv*2.2+vec2(time*0.02,-time*0.015));
    float neb2=fbm(uv*4.0-vec2(time*0.03,0.0)+neb*1.5);
    float veilA=mix(0.50,0.68,y)+0.10*neb;
    vec3 veil=mix(vec3(0.10,0.02,0.20),vec3(0.03,0.0,0.08),y);
    vec4 col=vec4(veil*veilA,veilA);
    vec3 wisps=mix(vec3(0.45,0.15,0.75),vec3(0.95,0.35,0.85),neb2)*pow(neb2,3.0)*0.55;
    col.rgb+=wisps;
    vec2 g=px/18.0;
    float h=hash(floor(g));
    col.rgb+=vec3(0.9,0.8,1.0)*step(0.985,h)*smoothstep(0.4,0.0,length(fract(g)-0.5))*(0.5+0.5*sin(time*2.0+h*50.0));
    // Magic circle.
    vec2 d=px-circleCenter;
    d.y*=2.6;                                  // seen in perspective, lying on the floor
    float r=length(d)/circleRadius, a=atan(d.y,d.x);
    float spin=time*(0.15+castLevel*1.2);
    float ring=smoothstep(0.012,0.0,abs(r-1.0))+smoothstep(0.010,0.0,abs(r-0.86))*0.8+smoothstep(0.008,0.0,abs(r-0.55))*0.6;
    float ticks=step(0.5,fract((a+spin)/TAU*48.0))*smoothstep(0.03,0.0,abs(r-0.93));
    float spokes=smoothstep(0.012,0.0,abs(sin((a-spin*0.6)*6.0))*r)*step(0.55,r)*step(r,0.86)*0.35;
    float circle=(ring+ticks*0.8+spokes)*smoothstep(1.3,0.95,r);
    vec3 cc=mix(vec3(0.70,0.40,1.0),vec3(1.0,0.85,1.0),castLevel);
    col.rgb+=cc*circle*(0.35+castLevel*1.4);
    col.rgb+=cc*exp(-r*r*1.5)*0.18*(0.4+castLevel*2.0);
    // Darken the edges.
    vec2 v=px/screen-0.5;
    float vig=smoothstep(0.35,0.85,length(v*vec2(1.2,1.0)));
    col=col+vec4(0.0,0.0,0.0,vig*0.35)*(1.0-col.a);
    Frag=col*fade;
}
)";
// Flowing energy between two runes.
const char* beamFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform vec2 a, b; uniform float width, time, intensity; uniform vec3 color;
float hash(float n){ return fract(sin(n)*43758.5453); }
float noise(float x){ float i=floor(x), f=fract(x); f=f*f*(3.0-2.0*f); return mix(hash(i),hash(i+1.0),f); }
void main(){
    vec2 ba=b-a, pa=Local-a;
    float len=max(length(ba),1.0);
    float h=clamp(dot(pa,ba)/(len*len),0.0,1.0);
    vec2 dir=ba/len, n=vec2(-dir.y,dir.x);
    float along=h*len;
    float wobble=(noise(along*0.05-time*3.0)-0.5)*width*1.6*sin(h*3.14159);
    float d=abs(dot(pa,n)-wobble);
    float core=exp(-d*d/(width*width*0.18));
    float glowv=exp(-d/(width*1.6));
    float flow=0.6+0.4*noise(along*0.12-time*9.0);
    float ends=smoothstep(0.0,0.12,h)*smoothstep(1.0,0.88,h);
    vec3 c=(mix(color,vec3(1.0),0.6)*core*1.4+color*glowv*0.7)*flow*intensity*ends;
    Frag=vec4(c,0.0);
}
)";
float easeOut(float t) { t = std::clamp(t, 0.0f, 1.0f); return 1.0f - (1.0f - t) * (1.0f - t); }
}  // namespace

const char* FinalTreatGame::glyphName(int glyph) { return GLYPHS[std::clamp(glyph, 0, GLYPH_COUNT - 1)].name; }

float FinalTreatGame::rand01() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return float(rng_ & 0xFFFFFFu) / float(0x1000000);
}

bool FinalTreatGame::initGL() {
    runeProgram_ = gfx::makeProgram(quadVS, runeFS);
    backdropProgram_ = gfx::makeProgram(quadVS, backdropFS);
    beamProgram_ = gfx::makeProgram(quadVS, beamFS);
    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindVertexArray(0);
    runes_.reserve(12);
    slots_.reserve(8);
    return runeProgram_ && backdropProgram_ && beamProgram_;
}

void FinalTreatGame::destroyGL() {
    for (GLuint p : {runeProgram_, backdropProgram_, beamProgram_}) if (p) glDeleteProgram(p);
    glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &vbo_);
    runeProgram_ = backdropProgram_ = beamProgram_ = vao_ = vbo_ = 0;
}

void FinalTreatGame::reset(float aspect) {
    aspect_ = aspect;
    phase_ = Phase::Intro;
    phaseTime_ = castTime_ = 0.0f;
    round_ = 0;
    runes_.clear();
    slots_.clear();
    pinchLost_ = {};
    toastTime_ = 10.0f;
    button_.reset();
    button_.center = {0.5f, 0.655f};
    button_.radius = 0.07f;
    button_.dwellSeconds = 1.0f;
}

void FinalTreatGame::startRound(float aspect) {
    const int n = SPELL_LENGTH[round_];
    std::array<int, GLYPH_COUNT> order{};
    for (int i = 0; i < GLYPH_COUNT; ++i) order[i] = i;
    for (int i = GLYPH_COUNT - 1; i > 0; --i) std::swap(order[i], order[int(rand01() * float(i + 1)) % (i + 1)]);
    slots_.assign(n, Slot{});
    const float spacing = 0.16f;
    for (int i = 0; i < n; ++i) {
        const float t = n > 1 ? (float(i) - float(n - 1) * 0.5f) / (float(n - 1) * 0.5f) : 0.0f;
        slots_[i].pos = {0.5f + (float(i) - float(n - 1) * 0.5f) * spacing / aspect, 0.68f - 0.035f * (1.0f - t * t)};
        slots_[i].glyph = order[i];
    }
    const int total = n + DECOYS[round_];
    std::vector<int> glyphs(order.begin(), order.begin() + total);
    for (int i = total - 1; i > 0; --i) std::swap(glyphs[i], glyphs[int(rand01() * float(i + 1)) % (i + 1)]);
    runes_.assign(total, Rune{});
    for (int i = 0; i < total; ++i) {
        Rune& r = runes_[i];
        r.active = true;
        r.glyph = glyphs[i];
        // Spread the runes along a band, keeping them apart.
        glm::vec2 best{0.5f, 0.4f};
        float bestGap = -1.0f;
        for (int attempt = 0; attempt < 24; ++attempt) {
            const glm::vec2 c{0.09f + rand01() * 0.82f, 0.31f + rand01() * 0.18f};
            float gap = 10.0f;
            for (int k = 0; k < i; ++k) gap = std::min(gap, aspectDistance(c, runes_[k].home, aspect));
            if (gap > bestGap) { bestGap = gap; best = c; }
            if (gap > 0.16f) break;
        }
        r.home = best;
        r.pos = glm::vec2(0.5f, 0.68f);   // they burst out of the circle
        r.vel = (best - r.pos) * 3.0f;
        r.phase = rand01() * 6.28f;
        r.state = RuneState::Floating;
    }
}

void FinalTreatGame::startPlaying() {
    if (phase_ == Phase::Playing || phase_ == Phase::Casting) return;
    if (phase_ == Phase::Complete) reset(aspect_);
    phase_ = Phase::Playing;
    phaseTime_ = 0.0f;
    round_ = 0;
    button_.reset();
    events_.push(GameEvent::ButtonConfirm);
    startRound(aspect_);
}

void FinalTreatGame::onSnap() {
    if (listensForSnap()) startPlaying();
}

bool FinalTreatGame::blocksSwipe(int hand) const {
    for (const Rune& r : runes_)
        if (r.active && r.state == RuneState::Held && r.holder == hand) return true;
    return false;
}

void FinalTreatGame::toast(const std::string& text) {
    toast_ = text;
    toastTime_ = 0.0f;
}

void FinalTreatGame::place(Rune& r, int runeIndex, Slot& s, ParticleSystem& ps, float aspect) {
    r.state = RuneState::Snapping;
    r.stateTime = 0.0f;
    r.from = r.pos;
    r.holder = -1;
    r.slot = int(&s - slots_.data());
    s.rune = runeIndex;
    for (int k = 0; k < 10; ++k) {
        Particle* p = ps.emit();
        if (!p) break;
        p->pos = s.pos + glm::vec2(ps.randomInDisc(0.03f).x / aspect, ps.randomInDisc(0.03f).y);
        p->life = 0.35f;
        p->size = 0.012f;
        p->kind = ParticleKind::Glow;
        p->color = {0.85f, 0.6f, 1.0f, 0.7f};
    }
}

void FinalTreatGame::release(Rune& r, int runeIndex, float aspect) {
    (void)runeIndex;
    r.holder = -1;
    r.state = RuneState::Floating;
    // A rune let go low on the screen drifts back up into the band.
    r.home = {std::clamp(r.pos.x, 0.08f, 0.92f), std::clamp(r.pos.y, 0.31f, 0.49f)};
    (void)aspect;
}

void FinalTreatGame::update(float dt, const HandState* hands, size_t handCount, float aspect, float time,
                            ParticleSystem& ps) {
    dt = std::min(dt, 0.1f);
    aspect_ = aspect;
    phaseTime_ += dt;
    toastTime_ += dt;
    if (phase_ == Phase::Intro || phase_ == Phase::Complete) {
        const bool buttonOn = !(finale && phase_ == Phase::Complete);
        if (buttonOn && button_.update(dt, hands, handCount, aspect, phaseTime_ > 0.8f)) startPlaying();
        if (button_.hovered && !buttonWasHovered_ && phaseTime_ > 0.8f) events_.push(GameEvent::ButtonHover);
        buttonWasHovered_ = button_.hovered;
        if (phase_ == Phase::Complete && phaseTime_ < 2.0f) {
            for (int k = 0; k < int(dt * 70.0f) + 1; ++k) {
                Particle* p = ps.emit();
                if (!p) break;
                p->pos = {0.5f, 0.55f};
                const float a = ps.random01() * 6.2831853f, sp = 0.2f + ps.random01() * 0.7f;
                p->vel = {std::cos(a) * sp / aspect, std::sin(a) * sp};
                p->drag = 1.4f;
                p->life = 1.0f + ps.random01() * 0.8f;
                p->size = 0.008f + ps.random01() * 0.014f;
                p->kind = k % 2 ? ParticleKind::Spark : ParticleKind::Glow;
                p->color = glm::vec4(glm::mix(glm::vec3(0.75f, 0.45f, 1.0f), glm::vec3(1.0f, 0.85f, 1.0f), ps.random01()), 1.0f);
            }
        }
        if (phase_ != Phase::Playing) return;
    }

    for (Slot& s : slots_) {
        s.flash = std::max(0.0f, s.flash - dt * 2.0f);
        s.wrong = std::max(0.0f, s.wrong - dt * 1.6f);
        s.lit += ((s.correct ? 1.0f : 0.0f) - s.lit) * (1.0f - std::exp(-dt * 6.0f));
        s.preview = std::max(0.0f, s.preview - dt * 6.0f);
    }

    if (phase_ == Phase::Casting) {
        castTime_ += dt;
        if (castTime_ < 1.4f) {   // energy streams from every rune to the centre of the circle
            for (const Slot& s : slots_) {
                Particle* p = ps.emit();
                if (!p) break;
                p->pos = s.pos;
                p->vel = (glm::vec2(0.5f, 0.56f) - s.pos) * 1.6f;
                p->life = 0.6f;
                p->size = 0.010f + ps.random01() * 0.01f;
                p->kind = ParticleKind::Glow;
                p->color = {0.9f, 0.65f, 1.0f, 0.9f};
            }
        }
        if (castTime_ >= 1.4f && castTime_ - dt < 1.4f) {
            for (int k = 0; k < 120; ++k) {
                Particle* p = ps.emit();
                if (!p) break;
                const float a = ps.random01() * 6.2831853f, sp = 0.25f + ps.random01() * 0.9f;
                p->pos = {0.5f, 0.56f};
                p->vel = {std::cos(a) * sp / aspect, std::sin(a) * sp};
                p->drag = 1.8f;
                p->life = 0.8f + ps.random01() * 0.7f;
                p->size = 0.010f + ps.random01() * 0.02f;
                p->kind = k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
                p->color = glm::vec4(glm::mix(glm::vec3(0.8f, 0.5f, 1.0f), glm::vec3(1.0f), ps.random01() * 0.6f), 1.0f);
                p->fadeIn = 0.02f;
            }
        }
        if (castTime_ >= 2.6f) {
            ++round_;
            if (round_ >= ROUNDS) {
                events_.push(GameEvent::TreatVictory);
                phase_ = Phase::Complete;
                phaseTime_ = 0.0f;
                runes_.clear();
                slots_.clear();
                button_.reset();
                button_.center = {0.5f, 0.655f};
            } else {
                phase_ = Phase::Playing;
                startRound(aspect);
            }
        }
        for (Rune& r : runes_) {
            if (!r.active) continue;
            r.phase += dt;
            if (r.state != RuneState::Placed) {
                r.vel += (glm::vec2(r.pos.x, -0.2f) - r.pos) * 2.0f * dt;   // decoys drift away
                r.pos += r.vel * dt;
            }
        }
        return;
    }

    // Grab with a pinch; hold through short tracking dropouts.
    for (int h = 0; h < int(std::min<size_t>(handCount, 2)); ++h) {
        const HandState& hand = hands[h];
        int held = -1;
        for (size_t i = 0; i < runes_.size(); ++i)
            if (runes_[i].active && runes_[i].state == RuneState::Held && runes_[i].holder == h) held = int(i);
        if (held < 0 && hand.present && hand.pinching && (hand.pinchStarted || hand.presentFor < 0.3f)) {
            int best = -1;
            float bestD = GRAB_RADIUS;
            for (size_t i = 0; i < runes_.size(); ++i) {
                const Rune& r = runes_[i];
                if (!r.active || r.cooldown > 0.0f) continue;
                if (r.state != RuneState::Floating && r.state != RuneState::Rejected) continue;
                const float d = aspectDistance(r.pos, hand.pinchPoint, aspect);
                if (d < bestD) { bestD = d; best = int(i); }
            }
            if (best >= 0) {
                runes_[best].state = RuneState::Held;
                events_.push(GameEvent::TreatPickup);
                runes_[best].holder = h;
                runes_[best].stateTime = 0.0f;
            }
        } else if (held >= 0 && (!hand.present || hand.pinchReleased || !hand.pinching)) {
            Rune& r = runes_[held];
            int bestSlot = -1;
            float bestD = SNAP_RADIUS;
            for (size_t s = 0; s < slots_.size(); ++s) {
                if (slots_[s].rune >= 0) continue;
                const float d = aspectDistance(r.pos, slots_[s].pos, aspect);
                if (d < bestD) { bestD = d; bestSlot = int(s); }
            }
            if (bestSlot >= 0) place(r, held, slots_[bestSlot], ps, aspect);
            else release(r, held, aspect);
        }
    }

    // Glow on the rune a hand could grab right now.
    for (Rune& r : runes_) {
        float want = 0.0f;
        if (r.active && (r.state == RuneState::Floating || r.state == RuneState::Rejected))
            for (int h = 0; h < int(std::min<size_t>(handCount, 2)); ++h)
                if (hands[h].present && aspectDistance(r.pos, hands[h].pinchPoint, aspect) < GRAB_RADIUS) want = 0.7f;
        if (r.state == RuneState::Held) want = 1.0f;
        if (r.state == RuneState::Placed) want = slots_[r.slot].correct ? 1.0f : 0.3f;
        r.glow += (want - r.glow) * (1.0f - std::exp(-dt * 10.0f));
    }

    bool allCorrect = !slots_.empty();
    for (size_t i = 0; i < runes_.size(); ++i) {
        Rune& r = runes_[i];
        if (!r.active) continue;
        r.phase += dt;
        r.stateTime += dt;
        r.cooldown = std::max(0.0f, r.cooldown - dt);
        r.shake = std::max(0.0f, r.shake - dt * 2.2f);
        switch (r.state) {
            case RuneState::Floating:
            case RuneState::Rejected: {
                r.home.x += std::sin(r.phase * 0.3f + float(i)) * 0.012f * dt;
                r.home.x = std::clamp(r.home.x, 0.08f, 0.92f);
                r.home.y += (std::clamp(r.home.y, 0.31f, 0.49f) - r.home.y) * dt;
                const glm::vec2 goal = r.home + glm::vec2(0.006f * std::sin(r.phase * 0.9f), 0.012f * std::sin(r.phase * 1.4f));
                r.vel += (goal - r.pos) * 7.0f * dt;
                r.vel *= std::exp(-2.6f * dt);
                r.pos += r.vel * dt;
                if (r.state == RuneState::Rejected && r.stateTime > 0.6f) r.state = RuneState::Floating;
                break;
            }
            case RuneState::Held: {
                const HandState& hand = hands[r.holder];
                const glm::vec2 goal = hand.pinchPoint;
                const float k = 160.0f, c = 2.0f * std::sqrt(k) * 0.9f;
                r.vel += ((goal - r.pos) * k - r.vel * c) * dt;
                r.pos += r.vel * dt;
                for (Slot& s : slots_)
                    if (s.rune < 0 && aspectDistance(r.pos, s.pos, aspect) < SNAP_RADIUS * 1.25f) s.preview = 1.0f;
                break;
            }
            case RuneState::Snapping: {
                Slot& s = slots_[r.slot];
                const float u = easeOut(r.stateTime / 0.18f);
                r.pos = glm::mix(r.from, s.pos, u);
                if (r.stateTime >= 0.18f) {
                    r.pos = s.pos;
                    r.vel = {0.0f, 0.0f};
                    if (r.glyph == s.glyph) {
                        r.state = RuneState::Placed;
                        s.correct = true;
                        s.flash = 1.0f;
                        events_.push(GameEvent::TreatPlace);
                        for (int k = 0; k < 36; ++k) {
                            Particle* p = ps.emit();
                            if (!p) break;
                            const float a = ps.random01() * 6.2831853f, sp = 0.12f + ps.random01() * 0.35f;
                            p->pos = s.pos;
                            p->vel = {std::cos(a) * sp / aspect, std::sin(a) * sp};
                            p->drag = 2.5f;
                            p->life = 0.5f + ps.random01() * 0.5f;
                            p->size = 0.008f + ps.random01() * 0.012f;
                            p->kind = k % 3 == 0 ? ParticleKind::Spark : ParticleKind::Glow;
                            p->color = glm::vec4(GLYPHS[r.glyph].color, 1.0f);
                            p->fadeIn = 0.02f;
                        }
                    } else {
                        r.state = RuneState::Placed;   // sits briefly, shaking, then floats away
                        r.shake = 1.0f;
                        s.wrong = 1.0f;
                        toast("That seal does not go there - check the certificate above");
                        events_.push(GameEvent::TreatWrong);
                    }
                }
                break;
            }
            case RuneState::Placed: {
                Slot& s = slots_[r.slot];
                r.pos = s.pos + glm::vec2(std::sin(r.stateTime * 45.0f) * 0.008f * r.shake, 0.0f);
                if (!s.correct && r.stateTime > 0.62f) {
                    r.state = RuneState::Rejected;
                    r.stateTime = 0.0f;
                    r.cooldown = 0.35f;
                    r.vel = {(rand01() - 0.5f) * 0.3f, -0.55f};
                    r.home = {std::clamp(r.pos.x + (rand01() - 0.5f) * 0.2f, 0.08f, 0.92f), 0.33f + rand01() * 0.14f};
                    r.slot = -1;
                    s.rune = -1;
                }
                break;
            }
        }
    }
    for (const Slot& s : slots_) allCorrect = allCorrect && s.correct;
    if (allCorrect) {
        phase_ = Phase::Casting;
        events_.push(GameEvent::TreatStamp);
        castTime_ = 0.0f;
        for (Rune& r : runes_)
            if (r.state != RuneState::Placed) { r.state = RuneState::Floating; r.holder = -1; }
    }
    (void)time;
}

void FinalTreatGame::drawRune(Ui& ui, glm::vec2 c, float radiusPx, int glyph, glm::vec3 color, float glow, float stone,
                              float alpha, float time) {
    if (alpha <= 0.0f) return;
    const GlyphDef& g = GLYPHS[std::clamp(glyph, 0, GLYPH_COUNT - 1)];
    glUseProgram(runeProgram_);
    float segs[16] = {};
    for (int i = 0; i < g.count; ++i) {
        segs[i * 4 + 0] = g.segs[i].ax; segs[i * 4 + 1] = g.segs[i].ay;
        segs[i * 4 + 2] = g.segs[i].bx; segs[i * 4 + 3] = g.segs[i].by;
    }
    const glm::vec2 extent(radiusPx * 1.35f);
    glUniform2fv(glGetUniformLocation(runeProgram_, "screen"), 1, glm::value_ptr(ui.size()));
    glUniform2fv(glGetUniformLocation(runeProgram_, "center"), 1, glm::value_ptr(c));
    glUniform2fv(glGetUniformLocation(runeProgram_, "extent"), 1, glm::value_ptr(extent));
    glUniform4fv(glGetUniformLocation(runeProgram_, "segs"), 4, segs);
    glUniform1i(glGetUniformLocation(runeProgram_, "segCount"), g.count);
    glUniform3fv(glGetUniformLocation(runeProgram_, "color"), 1, glm::value_ptr(color));
    glUniform1f(glGetUniformLocation(runeProgram_, "glow"), glow);
    glUniform1f(glGetUniformLocation(runeProgram_, "stone"), stone);
    glUniform1f(glGetUniformLocation(runeProgram_, "alpha"), alpha);
    glUniform1f(glGetUniformLocation(runeProgram_, "time"), time);
    glUniform1f(glGetUniformLocation(runeProgram_, "radius"), radiusPx);
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void FinalTreatGame::drawBeam(Ui& ui, glm::vec2 a, glm::vec2 b, float width, glm::vec3 color, float intensity,
                              float time) {
    const glm::vec2 c = (a + b) * 0.5f;
    const glm::vec2 extent = glm::abs(b - a) * 0.5f + glm::vec2(width * 5.0f);
    glUseProgram(beamProgram_);
    glUniform2fv(glGetUniformLocation(beamProgram_, "screen"), 1, glm::value_ptr(ui.size()));
    glUniform2fv(glGetUniformLocation(beamProgram_, "center"), 1, glm::value_ptr(c));
    glUniform2fv(glGetUniformLocation(beamProgram_, "extent"), 1, glm::value_ptr(extent));
    const glm::vec2 la = a - c, lb = b - c;
    glUniform2fv(glGetUniformLocation(beamProgram_, "a"), 1, glm::value_ptr(la));
    glUniform2fv(glGetUniformLocation(beamProgram_, "b"), 1, glm::value_ptr(lb));
    glUniform1f(glGetUniformLocation(beamProgram_, "width"), width);
    glUniform1f(glGetUniformLocation(beamProgram_, "time"), time);
    glUniform1f(glGetUniformLocation(beamProgram_, "intensity"), intensity);
    glUniform3fv(glGetUniformLocation(beamProgram_, "color"), 1, glm::value_ptr(color));
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void FinalTreatGame::renderBackdrop(Ui& ui, float aspect, float time) {
    (void)aspect;
    const glm::vec2 W = ui.size();
    glUseProgram(backdropProgram_);
    glUniform2fv(glGetUniformLocation(backdropProgram_, "screen"), 1, glm::value_ptr(W));
    const glm::vec2 c = W * 0.5f;
    glUniform2fv(glGetUniformLocation(backdropProgram_, "center"), 1, glm::value_ptr(c));
    glUniform2fv(glGetUniformLocation(backdropProgram_, "extent"), 1, glm::value_ptr(c));
    const glm::vec2 circle = ui.uvToPx(glm::vec2(0.5f, 0.70f));
    glUniform2fv(glGetUniformLocation(backdropProgram_, "circleCenter"), 1, glm::value_ptr(circle));
    glUniform1f(glGetUniformLocation(backdropProgram_, "circleRadius"), W.y * 0.48f);
    glUniform1f(glGetUniformLocation(backdropProgram_, "time"), time);
    float cast = 0.0f;
    if (phase_ == Phase::Casting) cast = std::sin(std::clamp(castTime_ / 2.6f, 0.0f, 1.0f) * 3.14159f);
    if (phase_ == Phase::Complete) cast = std::max(0.0f, 1.0f - phaseTime_ / 2.0f);
    glUniform1f(glGetUniformLocation(backdropProgram_, "castLevel"), cast);
    glUniform1f(glGetUniformLocation(backdropProgram_, "fade"), 1.0f);
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void FinalTreatGame::renderBack(Ui& ui, float aspect, float time) {
    (void)aspect;
    const float s = ui.scale();
    const float H = ui.size().y;
    const float castBoost = phase_ == Phase::Casting ? 1.0f + 1.5f * std::sin(std::min(castTime_ / 2.6f, 1.0f) * 3.14159f) : 1.0f;
    // Energy between neighbouring correct runes.
    for (size_t i = 0; i + 1 < slots_.size(); ++i) {
        const Slot& a = slots_[i];
        const Slot& b = slots_[i + 1];
        const float k = std::min(a.lit, b.lit);
        if (k <= 0.01f) continue;
        const glm::vec2 pa = ui.uvToPx(a.pos), pb = ui.uvToPx(b.pos);
        const glm::vec2 dir = glm::normalize(pb - pa);
        const float inset = SLOT_RADIUS * H * 0.95f;
        drawBeam(ui, pa + dir * inset, pb - dir * inset, 7.0f * s, glm::vec3(0.82f, 0.55f, 1.0f), k * castBoost, time);
    }
    // Slots: numbered circles of light; a gentle red pulse after a wrong rune.
    for (size_t i = 0; i < slots_.size(); ++i) {
        const Slot& sl = slots_[i];
        const glm::vec2 c = ui.uvToPx(sl.pos);
        const float r = SLOT_RADIUS * H;
        const glm::vec3 base = glm::mix(glm::vec3(0.72f, 0.5f, 1.0f), GLYPHS[sl.glyph].color, sl.lit);
        const glm::vec3 col = glm::mix(base, glm::vec3(1.0f, 0.35f, 0.4f), sl.wrong);
        ui.glow(c, r * (2.2f + sl.flash), glm::vec4(col, 0.25f + 0.5f * sl.lit + 0.6f * sl.flash + 0.35f * sl.preview));
        ui.disc(c, r, glm::vec4(0.08f, 0.02f, 0.16f, 0.55f), glm::vec4(0.15f, 0.05f, 0.28f, 0.65f));
        ui.ring(c, r, (2.5f + 2.0f * sl.preview) * s, glm::vec4(col, 0.65f + 0.35f * sl.preview), 8.0f * s);
        if (sl.lit < 0.5f) {
            for (int k = 0; k < 6; ++k)
                ui.ring(c, r * 1.22f, 2.0f * s, glm::vec4(col, 0.35f), 0.0f, time * 0.08f + float(k) / 6.0f, 0.08f);
            if (sl.rune < 0) {
                TextStyle num;
                num.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.45f);
                ui.text(Font::Title, std::to_string(i + 1), c, 22.0f * s, Align::Center, num);
            }
        }
    }
    for (const Rune& r : runes_) {
        if (!r.active || r.state == RuneState::Held) continue;
        float alpha = 1.0f;
        if (phase_ == Phase::Casting && r.state != RuneState::Placed) alpha = std::max(0.0f, 1.0f - castTime_ / 0.8f);
        const float scale = r.state == RuneState::Placed ? 1.0f + 0.15f * (r.slot >= 0 ? slots_[r.slot].flash : 0.0f) : 1.0f;
        drawRune(ui, ui.uvToPx(r.pos), RUNE_RADIUS * H * scale, r.glyph, GLYPHS[r.glyph].color,
                 std::min(1.0f, r.glow * castBoost), 1.0f, alpha, time + float(r.glyph));
    }
}

void FinalTreatGame::renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time) {
    (void)aspect;
    const float s = ui.scale();
    const glm::vec2 W = ui.size();
    for (const Rune& r : runes_)
        if (r.active && r.state == RuneState::Held) {
            const glm::vec2 c = ui.uvToPx(r.pos);
            ui.glow(c, RUNE_RADIUS * W.y * 2.6f, glm::vec4(GLYPHS[r.glyph].color, 0.5f));
            drawRune(ui, c, RUNE_RADIUS * W.y * 1.12f, r.glyph, GLYPHS[r.glyph].color, 1.0f, 1.0f, 1.0f, time);
        }
    // Pinch cursors: a ring that closes as the fingers meet.
    if (phase_ == Phase::Playing)
        for (size_t h = 0; h < std::min<size_t>(handCount, 2); ++h) {
            if (!hands[h].present) continue;
            const glm::vec2 c = ui.uvToPx(hands[h].pinchPoint);
            const float closeness = std::clamp(1.0f - (hands[h].pinchRatio - 0.25f) / 0.6f, 0.0f, 1.0f);
            const float r = (26.0f - 12.0f * closeness) * s;
            const glm::vec4 col = hands[h].pinching ? glm::vec4(1.0f, 0.85f, 1.0f, 0.95f) : glm::vec4(0.8f, 0.6f, 1.0f, 0.7f);
            ui.ring(c, r, 2.5f * s, col, 8.0f * s);
            ui.glow(c, r * 1.4f, glm::vec4(0.75f, 0.45f, 1.0f, hands[h].pinching ? 0.6f : 0.25f));
        }

    // Spell recipe.
    if (phase_ == Phase::Playing || phase_ == Phase::Casting) {
        const int n = int(slots_.size());
        const float iconR = 21.0f * s, gap = 58.0f * s;
        const float halfW = std::max(200.0f * s, (float(n) * gap) * 0.5f + 40.0f * s);
        const glm::vec2 c(W.x * 0.5f, 64.0f * s);
        PanelStyle ps;
        ps.top = glm::vec4(0.16f, 0.06f, 0.26f, 0.85f);
        ps.bottom = glm::vec4(0.06f, 0.02f, 0.12f, 0.88f);
        ps.border = glm::vec4(0.85f, 0.6f, 1.0f, 0.6f);
        ps.glow = glm::vec4(0.7f, 0.4f, 1.0f, 0.3f);
        ui.panel(c, glm::vec2(halfW, 52.0f * s), 20.0f * s, ps);
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Certificate part %d of %d  \xE2\x80\xA2  %s", round_ + 1, ROUNDS, SPELL_NAMES[round_]);
        TextStyle head;
        head.color = glm::vec4(1.0f, 0.9f, 1.0f, 1.0f);
        head.glow = glm::vec4(0.8f, 0.45f, 1.0f, 0.5f);
        head.glowWidth = 6.0f * s;
        ui.text(Font::Title, buf, c + glm::vec2(0.0f, -28.0f * s), 18.0f * s, Align::Center, head);
        for (int i = 0; i < n; ++i) {
            const glm::vec2 ic = c + glm::vec2((float(i) - float(n - 1) * 0.5f) * gap, 14.0f * s);
            const bool done = slots_[i].correct;
            drawRune(ui, ic, iconR, slots_[i].glyph, GLYPHS[slots_[i].glyph].color, done ? 1.0f : 0.35f, 0.0f,
                     done ? 1.0f : 0.8f, time);
            if (i + 1 < n) {
                TextStyle arrow;
                arrow.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.35f);
                ui.text(Font::Body, "\xE2\x86\x92", ic + glm::vec2(gap * 0.5f, 0.0f), 14.0f * s, Align::Center, arrow);
            }
        }
    }
    if (phase_ == Phase::Casting) {
        const float t = castTime_;
        const float a = std::clamp((t - 1.2f) / 0.3f, 0.0f, 1.0f) * std::clamp((2.6f - t) / 0.4f, 0.0f, 1.0f);
        TextStyle big;
        big.color = glm::vec4(1.0f, 0.95f, 1.0f, a);
        big.glow = glm::vec4(0.85f, 0.5f, 1.0f, 0.9f * a);
        big.glowWidth = 10.0f * s;
        big.shadow.a *= a;
        const float pop = 1.0f + 0.3f * std::exp(-std::max(t - 1.2f, 0.0f) * 6.0f);
        ui.text(Font::Title, round_ + 1 < ROUNDS ? "Part Complete!" : "Certificate Complete!", W * glm::vec2(0.5f, 0.42f),
                44.0f * s * pop, Align::Center, big);
        TextStyle sub;
        sub.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.85f * a);
        ui.text(Font::Body, round_ + 1 < ROUNDS ? "Next part of the certificate..." : "Mared did it, with a little help",
                W * glm::vec2(0.5f, 0.42f) + glm::vec2(0.0f, 40.0f * s), 18.0f * s, Align::Center, sub);
    }
    if (toastTime_ < 2.4f) {
        const float a = std::clamp(toastTime_ / 0.15f, 0.0f, 1.0f) * std::clamp((2.4f - toastTime_) / 0.4f, 0.0f, 1.0f);
        PanelStyle ts;
        ts.top = glm::vec4(0.30f, 0.06f, 0.14f, 0.85f * a);
        ts.bottom = glm::vec4(0.18f, 0.03f, 0.08f, 0.88f * a);
        ts.border = glm::vec4(1.0f, 0.55f, 0.65f, 0.55f * a);
        ts.shadow = 0.4f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.84f);
        const float w = ui.measure(Font::Bold, toast_, 16.0f * s) * 0.5f + 26.0f * s;
        ui.panel(c, glm::vec2(w, 21.0f * s), 21.0f * s, ts);
        TextStyle tt;
        tt.color = glm::vec4(1.0f, 0.92f, 0.94f, a);
        ui.text(Font::Bold, toast_, c, 16.0f * s, Align::Center, tt);
    }

    if (phase_ == Phase::Intro || phase_ == Phase::Complete) {
        const bool intro = phase_ == Phase::Intro;
        const float a = std::clamp(phaseTime_ / 0.5f, 0.0f, 1.0f);
        PanelStyle card;
        card.top = glm::vec4(0.15f, 0.05f, 0.26f, 0.90f * a);
        card.bottom = glm::vec4(0.05f, 0.01f, 0.10f, 0.92f * a);
        card.border = glm::vec4(0.88f, 0.65f, 1.0f, 0.7f * a);
        card.borderWidth = 2.0f;
        card.glow = glm::vec4(0.7f, 0.4f, 1.0f, 0.4f * a);
        card.glowRadius = 24.0f * s;
        card.shadow = 0.5f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.45f);
        ui.panel(c, glm::vec2(330.0f, 250.0f) * s, 26.0f * s, card);
        TextStyle title;
        title.color = glm::vec4(1.0f, 0.88f, 1.0f, a);
        title.glow = glm::vec4(0.8f, 0.4f, 1.0f, 0.8f * a);
        title.glowWidth = 9.0f * s;
        TextStyle body;
        body.color = glm::vec4(1.0f, 0.96f, 1.0f, 0.92f * a);
        body.shadow.a *= a;
        TextStyle dim = body;
        dim.color.a = 0.7f * a;
        if (intro) {
            ui.text(Font::Title, "THE FINAL TREAT", c + glm::vec2(0.0f, -205.0f * s), 38.0f * s, Align::Center, title);
            for (int k = 0; k < 3; ++k) {
                const int g = (k * 4 + 1) % GLYPH_COUNT;
                drawRune(ui, c + glm::vec2(float(k - 1) * 62.0f * s, -148.0f * s), 21.0f * s, g, GLYPHS[g].color,
                         0.8f, 1.0f, a, time + float(k));
            }
            const float x = c.x - 255.0f * s;
            float y = c.y - 92.0f * s;
            const char* lines[] = {"Help Beheeg finish Mared's certificate",
                                   "Pinch a magic seal to pick it up",
                                   "Carry it to its numbered circle and let go",
                                   "Three parts: name, signatures, seal"};
            const Icon icons[] = {Icon::Star, Icon::Hand, Icon::Check, Icon::Star};
            for (int k = 0; k < 4; ++k) {
                ui.icon(icons[k], glm::vec2(x + 20.0f * s, y), 15.0f * s, glm::vec4(0.9f, 0.7f, 1.0f, a), 6.0f * s);
                ui.text(Font::Body, lines[k], glm::vec2(x + 50.0f * s, y), 17.0f * s, Align::Left, body);
                y += 44.0f * s;
            }
        } else {
            ui.text(Font::Title, "The Certificate is Ready!", c + glm::vec2(0.0f, -190.0f * s), 36.0f * s, Align::Center, title);
            for (int k = 0; k < 5; ++k)
                drawRune(ui, c + glm::vec2(float(k - 2) * 64.0f * s, -110.0f * s), 24.0f * s, (k * 3) % GLYPH_COUNT,
                         GLYPHS[(k * 3) % GLYPH_COUNT].color, 1.0f, 1.0f, a, time);
            ui.text(Font::Body, "Name, signatures and seal: all done", c + glm::vec2(0.0f, -50.0f * s), 18.0f * s, Align::Center, body);
            ui.text(Font::Body, finale ? "The final chapter begins..." : "Swipe up to return to the portals",
                    c + glm::vec2(0.0f, -16.0f * s), 16.0f * s, Align::Center, dim);
        }
        if (!intro && finale) return;
        const glm::vec2 bc = ui.uvToPx(button_.center);
        const float br = button_.radius * W.y;
        const float pulse = 1.0f + 0.04f * std::sin(time * 4.0f);
        ui.disc(bc, br * pulse * (1.0f + 0.08f * button_.hover), glm::vec4(0.9f, 0.7f, 1.0f, a),
                glm::vec4(0.5f, 0.2f, 0.85f, a), glm::vec4(1.0f, 0.9f, 1.0f, a), 2.0f * s, 16.0f * s,
                glm::vec4(0.75f, 0.4f, 1.0f, (0.5f + 0.5f * button_.hover) * a));
        ui.ring(bc, br * 1.25f, 5.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.2f * a));
        ui.ring(bc, br * 1.25f, 6.0f * s, glm::vec4(1.0f, 0.9f, 1.0f, a), 10.0f * s, 0.0f, button_.progress);
        TextStyle btn;
        btn.color = glm::vec4(0.18f, 0.03f, 0.3f, a);
        btn.shadow = glm::vec4(1.0f, 1.0f, 1.0f, 0.3f * a);
        btn.shadowOffset = glm::vec2(0.0f, 1.0f);
        ui.text(Font::Bold, intro ? "START" : "AGAIN", bc, 17.0f * s, Align::Center, btn);
        ui.text(Font::Body, "Hold your hand here or snap", bc + glm::vec2(0.0f, br * 1.25f + 20.0f * s), 15.0f * s,
                Align::Center, dim);
    }
}
