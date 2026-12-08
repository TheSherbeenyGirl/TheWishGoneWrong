// Screen-space particle system for smoke, glows, sparks and floating motes.
//
// Positions are in screen uv (0..1, y down); sizes are in screen-height units.
// Storage is preallocated: emitting and updating never allocate. Particles
// are drawn in two layers (behind / in front of the lamp) with one instanced
// draw each, using premultiplied alpha so smoke ("over") and light ("add")
// share one blend mode.
#pragma once

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

// Heart: a small glossy heart (romance effects), drawn "over" like smoke.
enum class ParticleKind : uint8_t { Smoke = 0, Glow = 1, Spark = 2, Mote = 3, Heart = 4 };

struct Particle {
    glm::vec2 pos{0.5f}, vel{0.0f};
    glm::vec2 swirlCenter{0.5f};
    glm::vec4 color{1.0f};     // rgb, peak alpha
    float age = 0.0f, life = 1.0f;
    float size = 0.05f, growth = 0.0f;   // size change per second
    float rotation = 0.0f, spin = 0.0f;
    float drag = 0.0f;         // 1/s velocity damping
    float buoyancy = 0.0f;     // upward acceleration (screen heights / s^2)
    float gravity = 0.0f;      // downward acceleration
    float swirl = 0.0f;        // tangential speed around swirlCenter
    float turbulence = 0.0f;   // noise-driven acceleration
    float fadeIn = 0.15f;      // share of life spent fading in
    float seed = 0.0f;
    ParticleKind kind = ParticleKind::Glow;
    uint8_t layer = 1;         // 0 = behind the lamp, 1 = in front
};

class ParticleSystem {
public:
    bool init(size_t capacity);
    void destroy();
    // Returns a particle to fill in, or nullptr when the pool is full.
    Particle* emit();
    void update(float dt, float aspect, float time);
    void render(int layer, float aspect, float time);
    void clear() { count_ = 0; }
    size_t count() const { return count_; }
    size_t count(ParticleKind kind) const;
    float random01();
    glm::vec2 randomInDisc(float radius);

private:
    std::vector<Particle> pool_;
    size_t count_ = 0;
    std::vector<float> instance_;
    GLuint program_ = 0, vao_ = 0, quadVbo_ = 0, instanceVbo_ = 0;
    GLint uAspect_ = -1, uTime_ = -1;
    uint32_t rng_ = 0x9E3779B9u;
};
