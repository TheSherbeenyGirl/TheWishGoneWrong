#include "cutie_game.h"

#include "gfx.h"
#include "particles.h"
#include "ui.h"

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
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
// A glossy heart. kind 0 pink, 1 golden, 2 broken (cracked, split, grey-violet),
// 3 the love meter (fill = level, liquid with a wavy surface).
const char* heartFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform float size, pop, glow, time, alpha, fill;
uniform int kind;
float sdHeart(vec2 p){
    p.x=abs(p.x);
    if(p.y+p.x>1.0) return sqrt(dot(p-vec2(0.25,0.75),p-vec2(0.25,0.75)))-sqrt(2.0)/4.0;
    return sqrt(min(dot(p-vec2(0.0,1.0),p-vec2(0.0,1.0)),dot(p-0.5*max(p.x+p.y,0.0),p-0.5*max(p.x+p.y,0.0))))*sign(p.x-p.y);
}
vec4 over(vec4 d,vec4 s){ return s+d*(1.0-s.a); }
void main(){
    vec2 q=Local/size;                  // y down, about -1..1
    float split=kind==2?max(pop,0.0)*0.35:0.0;
    q.x-=sign(q.x)*split;               // broken hearts fall apart in two halves
    q.y+=split*abs(q.x)*0.4;
    float grow=kind!=2&&pop>=0.0?1.0+pop*0.8:1.0;
    q/=grow;
    vec2 h=vec2(q.x,-q.y)*0.95+vec2(0.0,0.52);
    float d=sdHeart(h);
    float px=1.6/size;
    float inside=smoothstep(px,-px,d);
    vec3 base=kind==1?vec3(1.0,0.78,0.30):kind==2?vec3(0.42,0.33,0.50):vec3(1.0,0.38,0.62);
    vec3 light=kind==1?vec3(1.0,0.97,0.75):kind==2?vec3(0.66,0.58,0.72):vec3(1.0,0.78,0.88);
    vec3 c=mix(base*0.7,light,smoothstep(0.6,-0.6,q.y+q.x*0.3));
    if(kind==3){                         // love meter: glass shell with rising liquid
        float surface=1.0-2.0*fill+0.04*sin(q.x*7.0+time*3.0);
        float liquid=step(surface,q.y);
        c=mix(vec3(0.20,0.06,0.14),vec3(1.0,0.35,0.60)*(0.85+0.3*smoothstep(0.8,-0.2,q.y)),liquid);
        c+=vec3(1.0,0.8,0.9)*smoothstep(0.03,0.0,abs(q.y-surface))*liquid*0.0+vec3(1.0,0.75,0.88)*smoothstep(0.04,0.0,abs(q.y-surface))*0.6*step(0.01,fill);
        c=mix(c,vec3(1.0,0.92,0.96),smoothstep(-0.05,-0.12,d)*0.0);
    }
    float rimLine=smoothstep(0.10,0.0,abs(d))*0.7;
    c+=vec3(1.0)*smoothstep(0.35,0.0,length(q-vec2(-0.38,-0.30)))*0.45;   // gloss
    if(kind==2){                         // the crack
        float zig=abs(q.x-0.12*sin(q.y*9.0))-0.03;
        c=mix(c,vec3(0.08,0.03,0.10),smoothstep(0.02,-0.02,zig)*step(-0.85,q.y));
    }
    vec4 col=vec4(c*inside,inside);
    vec3 halo=kind==1?vec3(1.0,0.8,0.35):kind==2?vec3(0.5,0.4,0.7):vec3(1.0,0.45,0.70);
    col.rgb+=halo*(exp(-max(d,0.0)*5.0)*(0.25+0.8*glow))*(1.0-inside*0.6);
    col.rgb+=halo*rimLine*glow*0.6;
    float fade=kind!=2&&pop>=0.0?1.0-pop:kind==2&&pop>=0.0?1.0-pop:1.0;
    Frag=col*alpha*fade;
}
)";
// Rose-gold haze over the camera: warm gradient, drifting bokeh, soft light rays.
const char* backdropFS = R"(
#version 460 core
in vec2 Local; out vec4 Frag;
uniform vec2 screen; uniform float time, warmth;
float hash(float n){ return fract(sin(n)*43758.5453); }
void main(){
    vec2 px=Local+screen*0.5;
    vec2 uv=px/screen;
    float y=uv.y;
    vec3 top=vec3(0.42,0.10,0.26), bottom=vec3(0.20,0.04,0.14);
    float a=mix(0.38,0.58,y);
    vec3 c=mix(top,bottom,y)*a;
    // Light rays from the top corner.
    float ang=atan(px.y+screen.y*0.2,px.x-screen.x*0.15);
    float rays=pow(0.5+0.5*sin(ang*22.0+time*0.3),8.0)*(1.0-y)*0.12;
    c+=vec3(1.0,0.75,0.6)*rays*warmth;
    // Drifting bokeh.
    for(int i=0;i<22;i++){
        float fi=float(i);
        vec2 p=vec2(hash(fi*3.7),fract(hash(fi*9.1)-time*(0.010+0.02*hash(fi*1.3))))*screen;
        float r=screen.y*(0.02+0.05*hash(fi*5.3));
        float d=length(px-p)/r;
        float disc=smoothstep(1.0,0.85,d)*(0.6+0.4*smoothstep(0.6,1.0,d));
        vec3 bc=mix(vec3(1.0,0.55,0.75),vec3(1.0,0.85,0.6),hash(fi*7.7));
        c+=bc*disc*0.10*warmth;
    }
    vec2 v=uv-0.5;
    float vig=smoothstep(0.3,0.85,length(v*vec2(1.2,1.0)));
    Frag=vec4(c,a)+vec4(0.0,0.0,0.0,vig*0.3)*(1.0-a);
}
)";
}  // namespace

float CutiePatpotiGame::rand01() {
    rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
    return float(rng_ & 0xFFFFFFu) / float(0x1000000);
}

bool CutiePatpotiGame::initGL() {
    heartProgram_ = gfx::makeProgram(quadVS, heartFS);
    backdropProgram_ = gfx::makeProgram(quadVS, backdropFS);
    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &vao_);
    glGenBuffers(1, &vbo_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glBindVertexArray(0);
    hearts_.reserve(16);
    return heartProgram_ && backdropProgram_;
}

void CutiePatpotiGame::destroyGL() {
    for (GLuint p : {heartProgram_, backdropProgram_}) if (p) glDeleteProgram(p);
    glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &vbo_);
    heartProgram_ = backdropProgram_ = vao_ = vbo_ = 0;
}

void CutiePatpotiGame::reset(float aspect) {
    aspect_ = aspect;
    phase_ = Phase::Intro;
    phaseTime_ = playTime_ = spawnTimer_ = celebrate_ = 0.0f;
    love_ = caught_ = spawned_ = 0;
    shownLove_ = meterPulse_ = meterHurt_ = 0.0f;
    hearts_.clear();
    toastTime_ = 10.0f;
    events_.clear();
    button_.reset();
    button_.center = {0.5f, 0.655f};
    button_.radius = 0.075f;
    button_.dwellSeconds = 1.0f;
    buttonWasHovered_ = false;
}

void CutiePatpotiGame::startPlaying() {
    if (phase_ == Phase::Playing) return;
    if (phase_ == Phase::Complete) reset(aspect_);
    phase_ = Phase::Playing;
    phaseTime_ = 0.0f;
    spawnTimer_ = 0.3f;
    button_.reset();
    events_.push(GameEvent::ButtonConfirm);
}

void CutiePatpotiGame::onSnap() {
    if (listensForSnap()) startPlaying();
}

void CutiePatpotiGame::toast(const std::string& text) {
    toast_ = text;
    toastTime_ = 0.0f;
}

void CutiePatpotiGame::spawn() {
    Heart h;
    h.active = true;
    const float roll = rand01();
    // A broken heart about one time in four, never twice at the start; golden ones are rare.
    h.kind = (spawned_ > 2 && roll < 0.24f) ? HeartKind::Broken : (spawned_ > 4 && roll > 0.93f) ? HeartKind::Golden
                                                                                                  : HeartKind::Pink;
    h.size = h.kind == HeartKind::Golden ? 0.042f : 0.050f + rand01() * 0.012f;
    h.pos = {0.12f + rand01() * 0.76f, 1.08f};
    h.vel = {0.0f, -(0.10f + rand01() * 0.06f + std::min(playTime_, 40.0f) * 0.0012f)};
    h.phase = rand01() * 6.28f;
    ++spawned_;
    for (Heart& slot : hearts_)
        if (!slot.active) { slot = h; return; }
    if (hearts_.size() < 14) hearts_.push_back(h);
}

void CutiePatpotiGame::update(float dt, const HandState* hands, size_t handCount, float aspect, float time,
                              ParticleSystem& ps) {
    (void)time;
    dt = std::min(dt, 0.1f);
    aspect_ = aspect;
    phaseTime_ += dt;
    toastTime_ += dt;
    meterPulse_ = std::max(0.0f, meterPulse_ - dt * 2.5f);
    meterHurt_ = std::max(0.0f, meterHurt_ - dt * 2.0f);
    shownLove_ += (float(love_) - shownLove_) * (1.0f - std::exp(-dt * 6.0f));

    if (phase_ != Phase::Playing) {
        const bool enabled = phaseTime_ > 0.8f;
        if (button_.update(dt, hands, handCount, aspect, enabled)) startPlaying();
        if (button_.hovered && !buttonWasHovered_ && enabled) events_.push(GameEvent::ButtonHover);
        buttonWasHovered_ = button_.hovered;
        if (phase_ == Phase::Complete) {
            celebrate_ += dt;
            if (celebrate_ < 3.0f) {   // a shower of hearts
                for (int k = 0; k < int(dt * 50.0f) + 1; ++k) {
                    Particle* s = ps.emit();
                    if (!s) break;
                    s->pos = {ps.random01(), -0.05f};
                    s->vel = {(ps.random01() - 0.5f) * 0.1f, 0.18f + ps.random01() * 0.2f};
                    s->turbulence = 0.08f;
                    s->life = 2.5f + ps.random01();
                    s->size = 0.014f + ps.random01() * 0.016f;
                    s->spin = (ps.random01() - 0.5f) * 2.0f;
                    s->kind = ParticleKind::Heart;
                    s->color = glm::vec4(glm::mix(glm::vec3(1.0f, 0.35f, 0.6f), glm::vec3(1.0f, 0.8f, 0.9f), ps.random01()), 0.95f);
                }
            }
        }
        if (phase_ == Phase::Intro) return;
    }
    if (phase_ == Phase::Playing) {
        playTime_ += dt;
        spawnTimer_ -= dt;
        int alive = 0;
        for (const Heart& h : hearts_) alive += h.active && h.pop < 0.0f;
        if (spawnTimer_ <= 0.0f && alive < 7) {
            spawn();
            spawnTimer_ = 0.55f + rand01() * 0.35f;
        }
    }
    for (Heart& h : hearts_) {
        if (!h.active) continue;
        h.age += dt;
        h.phase += dt;
        if (h.pop >= 0.0f) {
            h.pop += dt / 0.45f;
            if (h.kind == HeartKind::Broken) h.pos.y += dt * 0.15f;
            if (h.pop >= 1.0f) h.active = false;
            continue;
        }
        h.pos += h.vel * dt;
        h.pos.x += std::sin(h.phase * 1.6f) * 0.035f * dt;
        if (h.pos.y < -0.1f) { h.active = false; continue; }
        if (phase_ != Phase::Playing) continue;
        // Touch: the index fingertip (or the pinch point) of either hand.
        for (size_t k = 0; k < std::min<size_t>(handCount, 2); ++k) {
            const HandState& hand = hands[k];
            if (!hand.present) continue;
            const float d = std::min(aspectDistance(hand.indexTip, h.pos, aspect),
                                     aspectDistance(hand.pinchPoint, h.pos, aspect));
            if (d > h.size + TOUCH_RADIUS) continue;
            h.pop = 0.0f;
            const glm::vec3 col = h.kind == HeartKind::Golden ? glm::vec3(1.0f, 0.82f, 0.35f)
                                  : h.kind == HeartKind::Broken ? glm::vec3(0.55f, 0.45f, 0.7f)
                                                                : glm::vec3(1.0f, 0.45f, 0.7f);
            if (h.kind == HeartKind::Broken) {
                love_ = std::max(0, love_ - 1);
                meterHurt_ = 1.0f;
                events_.push(GameEvent::CutieWrong);
                toast("Ouch, a broken heart! Avoid the cracked ones");
            } else {
                const int before = love_;
                love_ = std::min(GOAL, love_ + (h.kind == HeartKind::Golden ? 2 : 1));
                ++caught_;
                meterPulse_ = 1.0f;
                events_.push(h.kind == HeartKind::Golden ? GameEvent::CutieGolden : GameEvent::CutieHeart);
                const int quarter = GOAL / 4;
                if (love_ < GOAL && before / quarter != love_ / quarter) events_.push(GameEvent::CutieMilestone);
            }
            for (int i = 0; i < (h.kind == HeartKind::Broken ? 12 : 22); ++i) {
                Particle* s = ps.emit();
                if (!s) break;
                const float a = ps.random01() * 6.2831853f, sp = 0.12f + ps.random01() * 0.35f;
                s->pos = h.pos;
                s->vel = {std::cos(a) * sp / aspect, std::sin(a) * sp};
                s->drag = 2.0f;
                s->life = 0.5f + ps.random01() * 0.5f;
                s->size = (h.kind == HeartKind::Broken ? 0.006f : 0.010f) + ps.random01() * 0.01f;
                s->kind = h.kind == HeartKind::Broken ? ParticleKind::Mote : i % 3 == 0 ? ParticleKind::Heart : ParticleKind::Glow;
                s->color = glm::vec4(glm::mix(col, glm::vec3(1.0f), ps.random01() * 0.4f), 1.0f);
                s->fadeIn = 0.02f;
            }
            break;
        }
    }
    if (phase_ == Phase::Playing && love_ >= GOAL) {
        phase_ = Phase::Complete;
        phaseTime_ = 0.0f;
        celebrate_ = 0.0f;
        button_.reset();
        button_.center = {0.5f, 0.655f};
        buttonWasHovered_ = false;
        events_.push(GameEvent::CutieVictory);
        for (Heart& h : hearts_) if (h.active && h.pop < 0.0f) h.pop = 0.0f;
    }
}

void CutiePatpotiGame::drawHeart(Ui& ui, glm::vec2 c, float sizePx, int kind, float pop, float glow, float time,
                                 float alpha) {
    if (alpha <= 0.0f || sizePx < 1.0f) return;
    glUseProgram(heartProgram_);
    const glm::vec2 extent(sizePx * 1.9f);
    glUniform2fv(glGetUniformLocation(heartProgram_, "screen"), 1, glm::value_ptr(ui.size()));
    glUniform2fv(glGetUniformLocation(heartProgram_, "center"), 1, glm::value_ptr(c));
    glUniform2fv(glGetUniformLocation(heartProgram_, "extent"), 1, glm::value_ptr(extent));
    glUniform1f(glGetUniformLocation(heartProgram_, "size"), sizePx);
    glUniform1f(glGetUniformLocation(heartProgram_, "pop"), pop);
    glUniform1f(glGetUniformLocation(heartProgram_, "glow"), glow);
    glUniform1f(glGetUniformLocation(heartProgram_, "time"), time);
    glUniform1f(glGetUniformLocation(heartProgram_, "alpha"), alpha);
    glUniform1f(glGetUniformLocation(heartProgram_, "fill"), std::clamp(shownLove_ / float(GOAL), 0.0f, 1.0f));
    glUniform1i(glGetUniformLocation(heartProgram_, "kind"), kind);
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void CutiePatpotiGame::renderBackdrop(Ui& ui, float aspect, float time) {
    (void)aspect;
    const glm::vec2 W = ui.size();
    glUseProgram(backdropProgram_);
    glUniform2fv(glGetUniformLocation(backdropProgram_, "screen"), 1, glm::value_ptr(W));
    const glm::vec2 c = W * 0.5f;
    glUniform2fv(glGetUniformLocation(backdropProgram_, "center"), 1, glm::value_ptr(c));
    glUniform2fv(glGetUniformLocation(backdropProgram_, "extent"), 1, glm::value_ptr(c));
    glUniform1f(glGetUniformLocation(backdropProgram_, "time"), time);
    glUniform1f(glGetUniformLocation(backdropProgram_, "warmth"), 1.0f + 0.6f * meterPulse_);
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glBindVertexArray(vao_);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);
}

void CutiePatpotiGame::renderBack(Ui& ui, float aspect, float time) {
    (void)aspect;
    const float H = ui.size().y;
    for (const Heart& h : hearts_) {
        if (!h.active) continue;
        const float wobble = 1.0f + 0.05f * std::sin(h.phase * 4.0f);
        const int kind = h.kind == HeartKind::Golden ? 1 : h.kind == HeartKind::Broken ? 2 : 0;
        drawHeart(ui, ui.uvToPx(h.pos), h.size * H * wobble, kind, h.pop,
                  h.kind == HeartKind::Golden ? 1.0f : 0.35f, time, 1.0f);
    }
}

void CutiePatpotiGame::renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time) {
    (void)aspect;
    const float s = ui.scale();
    const glm::vec2 W = ui.size();
    // Fingertip cursors: a soft pink sparkle where you touch.
    if (phase_ == Phase::Playing)
        for (size_t k = 0; k < std::min<size_t>(handCount, 2); ++k) {
            if (!hands[k].present) continue;
            const glm::vec2 c = ui.uvToPx(hands[k].indexTip);
            ui.glow(c, 26.0f * s, glm::vec4(1.0f, 0.55f, 0.75f, 0.55f));
            ui.ring(c, 10.0f * s, 2.5f * s, glm::vec4(1.0f, 0.85f, 0.92f, 0.95f), 6.0f * s);
        }
    // Love meter (top centre).
    if (phase_ != Phase::Intro) {
        const glm::vec2 mc(W.x * 0.5f, 62.0f * s);
        PanelStyle ps;
        ps.top = glm::vec4(0.30f, 0.07f, 0.18f, 0.82f);
        ps.bottom = glm::vec4(0.16f, 0.03f, 0.10f, 0.86f);
        ps.border = glm::vec4(1.0f, 0.72f, 0.82f, 0.6f);
        ps.glow = glm::vec4(1.0f, 0.45f, 0.7f, 0.25f + 0.5f * meterPulse_);
        ui.panel(mc, glm::vec2(190.0f, 42.0f) * s, 20.0f * s, ps);
        const float shake = std::sin(meterHurt_ * 40.0f) * meterHurt_ * 5.0f * s;
        drawHeart(ui, mc + glm::vec2(-130.0f * s + shake, 0.0f), (30.0f + 5.0f * meterPulse_) * s, 3, -1.0f,
                  0.4f + 0.6f * meterPulse_, time, 1.0f);
        TextStyle head;
        head.color = glm::vec4(1.0f, 0.88f, 0.93f, 1.0f);
        head.glow = glm::vec4(1.0f, 0.45f, 0.7f, 0.4f);
        head.glowWidth = 5.0f * s;
        ui.text(Font::Bold, "LOVE METER", mc + glm::vec2(25.0f * s, -16.0f * s), 15.0f * s, Align::Center, head);
        const glm::vec2 barHalf(110.0f * s, 6.0f * s);
        const glm::vec2 barC = mc + glm::vec2(25.0f * s, 12.0f * s);
        PanelStyle track;
        track.top = track.bottom = glm::vec4(0.0f, 0.0f, 0.0f, 0.45f);
        track.border = glm::vec4(1.0f, 1.0f, 1.0f, 0.15f);
        track.borderWidth = 1.0f;
        track.shadow = 0.0f;
        ui.panel(barC, barHalf, barHalf.y, track);
        const float frac = std::clamp(shownLove_ / float(GOAL), 0.0f, 1.0f);
        if (frac > 0.005f) {
            PanelStyle bar;
            bar.top = glm::vec4(1.0f, 0.75f, 0.86f, 1.0f);
            bar.bottom = glm::vec4(1.0f, 0.35f, 0.6f, 1.0f);
            bar.border = glm::vec4(0.0f);
            bar.glow = glm::vec4(1.0f, 0.45f, 0.7f, 0.6f);
            bar.glowRadius = 8.0f * s;
            bar.shadow = 0.0f;
            const float w = std::max(barHalf.x * frac, barHalf.y);
            ui.panel(glm::vec2(barC.x - barHalf.x + w, barC.y), glm::vec2(w, barHalf.y), barHalf.y, bar);
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d / %d", love_, GOAL);
        TextStyle small;
        small.color = glm::vec4(1.0f, 1.0f, 1.0f, 0.75f);
        ui.text(Font::Body, buf, mc + glm::vec2(25.0f * s, 31.0f * s), 12.0f * s, Align::Center, small);
    }
    if (toastTime_ < 2.2f) {
        const float a = std::clamp(toastTime_ / 0.15f, 0.0f, 1.0f) * std::clamp((2.2f - toastTime_) / 0.4f, 0.0f, 1.0f);
        PanelStyle ts;
        ts.top = glm::vec4(0.30f, 0.10f, 0.30f, 0.88f * a);
        ts.bottom = glm::vec4(0.18f, 0.05f, 0.18f, 0.9f * a);
        ts.border = glm::vec4(0.85f, 0.6f, 1.0f, 0.6f * a);
        ts.shadow = 0.4f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.84f);
        const float w = ui.measure(Font::Bold, toast_, 16.0f * s) * 0.5f + 26.0f * s;
        ui.panel(c, glm::vec2(w, 21.0f * s), 21.0f * s, ts);
        TextStyle tt;
        tt.color = glm::vec4(1.0f, 0.93f, 0.98f, a);
        ui.text(Font::Bold, toast_, c, 16.0f * s, Align::Center, tt);
    }
    // Start and completion cards.
    if (phase_ != Phase::Playing) {
        const bool intro = phase_ == Phase::Intro;
        const float a = std::clamp(phaseTime_ / 0.5f, 0.0f, 1.0f);
        PanelStyle card;
        card.top = glm::vec4(0.32f, 0.08f, 0.20f, 0.90f * a);
        card.bottom = glm::vec4(0.15f, 0.03f, 0.09f, 0.92f * a);
        card.border = glm::vec4(1.0f, 0.75f, 0.85f, 0.75f * a);
        card.borderWidth = 2.0f;
        card.glow = glm::vec4(1.0f, 0.45f, 0.7f, 0.4f * a);
        card.glowRadius = 24.0f * s;
        card.shadow = 0.5f * a;
        const glm::vec2 c(W.x * 0.5f, W.y * 0.45f);
        ui.panel(c, glm::vec2(330.0f, 250.0f) * s, 26.0f * s, card);
        TextStyle title;
        title.color = glm::vec4(1.0f, 0.88f, 0.93f, a);
        title.glow = glm::vec4(1.0f, 0.45f, 0.70f, 0.8f * a);
        title.glowWidth = 9.0f * s;
        title.tracking = 0.03f;
        TextStyle body;
        body.color = glm::vec4(1.0f, 0.96f, 0.98f, 0.92f * a);
        body.shadow.a *= a;
        TextStyle dim = body;
        dim.color.a = 0.7f * a;
        if (intro) {
            ui.text(Font::Title, "CUTIE PATPOTI", c + glm::vec2(0.0f, -200.0f * s), 38.0f * s, Align::Center, title);
            const float rowX = c.x - 250.0f * s;
            const float y0 = c.y - 130.0f * s;
            const float gap = 46.0f * s;
            drawHeart(ui, glm::vec2(rowX + 20.0f * s, y0), 15.0f * s, 0, -1.0f, 0.5f, phaseTime_, a);
            ui.text(Font::Body, "Touch the pink hearts with a fingertip", glm::vec2(rowX + 50.0f * s, y0), 17.0f * s,
                    Align::Left, body);
            drawHeart(ui, glm::vec2(rowX + 20.0f * s, y0 + gap), 13.0f * s, 1, -1.0f, 1.0f, phaseTime_, a);
            ui.text(Font::Body, "Golden hearts count double", glm::vec2(rowX + 50.0f * s, y0 + gap), 17.0f * s,
                    Align::Left, body);
            drawHeart(ui, glm::vec2(rowX + 20.0f * s, y0 + 2.0f * gap), 15.0f * s, 2, -1.0f, 0.2f, phaseTime_, a);
            ui.text(Font::Body, "Avoid the broken hearts", glm::vec2(rowX + 50.0f * s, y0 + 2.0f * gap), 17.0f * s,
                    Align::Left, body);
            ui.icon(Icon::Star, glm::vec2(rowX + 20.0f * s, y0 + 3.0f * gap), 14.0f * s, glm::vec4(1.0f, 0.75f, 0.85f, a),
                    6.0f * s);
            ui.text(Font::Body, "Fill the love meter to win her heart", glm::vec2(rowX + 50.0f * s, y0 + 3.0f * gap),
                    17.0f * s, Align::Left, body);
        } else {
            ui.text(Font::Title, "She is smiling!", c + glm::vec2(0.0f, -190.0f * s), 42.0f * s, Align::Center, title);
            drawHeart(ui, c + glm::vec2(0.0f, -118.0f * s), (34.0f + 3.0f * std::sin(phaseTime_ * 5.0f)) * s, 3, -1.0f, 1.0f,
                      phaseTime_, a);
            char buf[96];
            std::snprintf(buf, sizeof(buf), "Love meter full in %d:%02d", int(playTime_) / 60, int(playTime_) % 60);
            ui.text(Font::Body, buf, c + glm::vec2(0.0f, -62.0f * s), 17.0f * s, Align::Center, body);
            ui.text(Font::Body, "Swipe up to return to the portals", c + glm::vec2(0.0f, -32.0f * s), 16.0f * s,
                    Align::Center, dim);
        }
        const glm::vec2 bc = ui.uvToPx(button_.center);
        const float br = button_.radius * W.y;
        const float pulse = 1.0f + 0.04f * std::sin(phaseTime_ * 4.0f);
        ui.disc(bc, br * pulse * (1.0f + 0.08f * button_.hover), glm::vec4(1.0f, 0.75f, 0.86f, a),
                glm::vec4(0.9f, 0.32f, 0.55f, a), glm::vec4(1.0f, 0.92f, 0.96f, a), 2.0f * s, 16.0f * s,
                glm::vec4(1.0f, 0.45f, 0.7f, (0.5f + 0.5f * button_.hover) * a));
        ui.ring(bc, br * 1.25f, 5.0f * s, glm::vec4(1.0f, 1.0f, 1.0f, 0.2f * a));
        ui.ring(bc, br * 1.25f, 6.0f * s, glm::vec4(1.0f, 0.9f, 0.95f, a), 10.0f * s, 0.0f, button_.progress);
        TextStyle btn;
        btn.color = glm::vec4(0.30f, 0.03f, 0.14f, a);
        btn.shadow = glm::vec4(1.0f, 1.0f, 1.0f, 0.3f * a);
        btn.shadowOffset = glm::vec2(0.0f, 1.0f);
        ui.text(Font::Bold, intro ? "START" : "AGAIN", bc, 17.0f * s, Align::Center, btn);
        ui.text(Font::Body, "Hold your hand here", bc + glm::vec2(0.0f, br * 1.25f + 20.0f * s), 15.0f * s,
                Align::Center, dim);
    }
}
