#include "particles.h"

#include "gfx.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr int FLOATS_PER_INSTANCE = 10;

const char* particleVS = R"(
#version 460 core
layout(location=0) in vec2 corner;
layout(location=1) in vec4 posSizeRot;
layout(location=2) in vec4 color;
layout(location=3) in vec2 seedKind;
uniform float aspect;
out vec2 Q; out vec4 Col; flat out float Seed; flat out int Kind;
void main(){
    Q=corner; Col=color; Seed=seedKind.x; Kind=int(seedKind.y+0.5);
    float c=cos(posSizeRot.w), s=sin(posSizeRot.w);
    vec2 r=vec2(c*corner.x-s*corner.y,s*corner.x+c*corner.y)*posSizeRot.z;
    vec2 ndc=vec2(posSizeRot.x*2.0-1.0,1.0-posSizeRot.y*2.0)+vec2(r.x*2.0/aspect,r.y*2.0);
    gl_Position=vec4(ndc,0.0,1.0);
}
)";

const char* particleFS = R"(
#version 460 core
in vec2 Q; in vec4 Col; flat in float Seed; flat in int Kind; out vec4 Frag;
uniform float time;
float hash(vec2 p){ return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453); }
float noise(vec2 p){
    vec2 i=floor(p), f=fract(p); f=f*f*(3.0-2.0*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),mix(hash(i+vec2(0,1)),hash(i+vec2(1,1)),f.x),f.y);
}
float fbm(vec2 p){
    float v=0.0,a=0.5;
    for(int i=0;i<4;++i){ v+=a*noise(p); p=p*2.07+vec2(5.3,1.7); a*=0.5; }
    return v;
}
void main(){
    float r=length(Q);
    if(r>1.0) discard;
    if(Kind==0){
        // Smoke puff: a soft round falloff whose edge is broken up by slowly
        // evolving noise, so no particle ever shows a hard or square edge.
        vec2 p=Q*2.1+vec2(Seed*13.7,Seed*7.1);
        float n=fbm(p+vec2(time*0.11,-time*0.07));
        float n2=fbm(p*2.3-vec2(time*0.05,time*0.09)+n);
        float edge=r+(n-0.5)*0.55+(n2-0.5)*0.25;
        float density=1.0-smoothstep(0.18,0.98,edge);
        density*=0.20+1.05*smoothstep(0.30,0.78,n2);   // wisps and gaps, not a flat blob
        density*=1.0-smoothstep(0.82,1.0,r);
        float a=clamp(density,0.0,1.0)*Col.a;
        if(a<0.003) discard;
        vec3 c=Col.rgb*(0.82+0.30*Q.y+0.20*(n2-0.5));     // lit from above, darker folds
        Frag=vec4(c*a,a);
    }else if(Kind==1){
        float g=exp(-r*r*4.5)*(1.0-smoothstep(0.85,1.0,r));
        Frag=vec4(Col.rgb*Col.a*g,0.0);
    }else if(Kind==2){
        float core=exp(-r*r*14.0);
        float rays=exp(-abs(Q.x)*16.0)*exp(-abs(Q.y)*2.6)+exp(-abs(Q.y)*16.0)*exp(-abs(Q.x)*2.6);
        float g=(core+rays*0.8)*(1.0-smoothstep(0.8,1.0,r));
        Frag=vec4(Col.rgb*Col.a*g,0.0);
    }else if(Kind==4){
        vec2 q=Q*1.25; q.y=-q.y+0.25;                      // heart, point down
        q.x=abs(q.x);
        float d;
        if(q.y+q.x>1.0) d=sqrt(dot(q-vec2(0.25,0.75),q-vec2(0.25,0.75)))-sqrt(2.0)/4.0;
        else d=sqrt(min(dot(q-vec2(0.0,1.0),q-vec2(0.0,1.0)),dot(q-0.5*max(q.x+q.y,0.0),q-0.5*max(q.x+q.y,0.0))))*sign(q.x-q.y);
        float a=smoothstep(0.06,-0.02,d)*Col.a;
        vec3 c=Col.rgb*(0.85+0.35*smoothstep(0.4,-0.2,length(Q-vec2(-0.3,-0.35))));
        Frag=vec4(c*a,a);
    }else{
        float tw=0.6+0.4*sin(time*7.0+Seed*40.0);
        float g=exp(-r*r*7.0)*tw;
        Frag=vec4(Col.rgb*Col.a*g,0.0);
    }
}
)";
}  // namespace

bool ParticleSystem::init(size_t capacity) {
    pool_.assign(capacity, Particle{});
    count_ = 0;
    instance_.assign(capacity * FLOATS_PER_INSTANCE, 0.0f);
    program_ = gfx::makeProgram(particleVS, particleFS);
    uAspect_ = glGetUniformLocation(program_, "aspect");
    uTime_ = glGetUniformLocation(program_, "time");
    const float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    glGenBuffers(1, &quadVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, quadVbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glGenBuffers(1, &instanceVbo_);
    glBindBuffer(GL_ARRAY_BUFFER, instanceVbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(instance_.size() * sizeof(float)), nullptr, GL_STREAM_DRAW);
    constexpr GLsizei stride = FLOATS_PER_INSTANCE * sizeof(float);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, nullptr);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(4 * sizeof(float)));
    glVertexAttribDivisor(2, 1);
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(8 * sizeof(float)));
    glVertexAttribDivisor(3, 1);
    glBindVertexArray(0);
    return program_ != 0;
}

void ParticleSystem::destroy() {
    if (program_) glDeleteProgram(program_);
    glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &quadVbo_);
    glDeleteBuffers(1, &instanceVbo_);
    program_ = vao_ = quadVbo_ = instanceVbo_ = 0;
    pool_.clear();
    instance_.clear();
    count_ = 0;
}

Particle* ParticleSystem::emit() {
    if (count_ >= pool_.size()) return nullptr;
    Particle& p = pool_[count_++];
    p = Particle{};
    p.seed = random01();
    return &p;
}

float ParticleSystem::random01() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return float(rng_ & 0xFFFFFFu) / float(0x1000000);
}

glm::vec2 ParticleSystem::randomInDisc(float radius) {
    const float a = random01() * 6.2831853f, r = std::sqrt(random01()) * radius;
    return glm::vec2(std::cos(a), std::sin(a)) * r;
}

size_t ParticleSystem::count(ParticleKind kind) const {
    size_t n = 0;
    for (size_t i = 0; i < count_; ++i) n += pool_[i].kind == kind;
    return n;
}

void ParticleSystem::update(float dt, float aspect, float time) {
    dt = std::clamp(dt, 0.0f, 0.1f);
    for (size_t i = 0; i < count_;) {
        Particle& p = pool_[i];
        p.age += dt;
        if (p.age >= p.life) {
            p = pool_[--count_];   // swap-remove; draw order does not matter
            continue;
        }
        glm::vec2 acc(0.0f, p.gravity - p.buoyancy);
        if (p.turbulence > 0.0f)
            acc += p.turbulence * glm::vec2(std::sin(p.pos.y * 9.0f + time * 1.7f + p.seed * 12.9f),
                                            std::cos(p.pos.x * 8.0f - time * 1.3f + p.seed * 7.3f));
        p.vel += acc * dt;
        p.vel *= std::exp(-p.drag * dt);
        glm::vec2 swirlVel(0.0f);
        if (p.swirl != 0.0f) {
            glm::vec2 d = p.pos - p.swirlCenter;
            d.x *= aspect;
            const float dist = std::max(glm::length(d), 1e-3f);
            const glm::vec2 tangent(-d.y / dist, d.x / dist);
            swirlVel = tangent * (p.swirl / (1.0f + dist * 5.0f));
            swirlVel.x /= aspect;
        }
        p.pos += (p.vel + swirlVel) * dt;
        p.size = std::max(0.001f, p.size + p.growth * dt);
        p.rotation += p.spin * dt;
        ++i;
    }
}

void ParticleSystem::render(int layer, float aspect, float time) {
    size_t n = 0;
    float* out = instance_.data();
    for (size_t i = 0; i < count_; ++i) {
        const Particle& p = pool_[i];
        if (p.layer != layer) continue;
        const float t = p.age / p.life;
        const float in = std::clamp(t / std::max(p.fadeIn, 1e-3f), 0.0f, 1.0f);
        const float fadeStart = p.kind == ParticleKind::Smoke ? 0.35f : 0.55f;
        const float u = std::clamp((t - fadeStart) / (1.0f - fadeStart), 0.0f, 1.0f);
        const float alpha = p.color.a * in * in * (3.0f - 2.0f * in) * (1.0f - u * u * (3.0f - 2.0f * u));
        if (alpha <= 0.002f) continue;
        out[0] = p.pos.x; out[1] = p.pos.y; out[2] = p.size; out[3] = p.rotation;
        out[4] = p.color.r; out[5] = p.color.g; out[6] = p.color.b; out[7] = alpha;
        out[8] = p.seed; out[9] = float(static_cast<int>(p.kind));
        out += FLOATS_PER_INSTANCE;
        ++n;
    }
    if (n == 0) return;
    glDisable(GL_DEPTH_TEST);
    gfx::blendPremultiplied();
    glUseProgram(program_);
    glUniform1f(uAspect_, aspect);
    glUniform1f(uTime_, time);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, instanceVbo_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(instance_.size() * sizeof(float)), nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(n * FLOATS_PER_INSTANCE * sizeof(float)), instance_.data());
    glDrawArraysInstanced(GL_TRIANGLES, 0, 6, GLsizei(n));
    glBindVertexArray(0);
}
