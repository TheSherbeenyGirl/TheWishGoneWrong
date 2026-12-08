// The three wish portals released by the lamp: emergence animation, hover and
// dwell selection with either hand, and the shader-drawn portal visuals.
#pragma once

#include "gestures.h"

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <array>
#include <string>

class Ui;
class ParticleSystem;

enum class PortalId { RichRich = 0, FinalTreat = 1, Third = 2 };

struct Portal {
    PortalId id = PortalId::RichRich;
    std::string title, subtitle;
    bool locked = false;
    glm::vec3 rim{1.0f}, deep{0.0f}, accent{1.0f};
    int kind = 0;               // shader identity: 0 gold, 1 arcane, 2 frost
    glm::vec2 slot{0.5f};       // resting centre (uv)
    glm::vec2 pos{0.5f};        // current centre (uv)
    float baseRadius = 0.13f;   // height units
    float radius = 0.0f;        // current, height units
    float appear = 0.0f;        // 0..1 emergence
    float hover = 0.0f;         // smoothed highlight
    float progress = 0.0f;      // dwell selection 0..1
    float alpha = 1.0f;
    float lockedHover = 0.0f;   // seconds a hand has rested on a locked portal
    bool hovered = false;
};

class PortalManager {
public:
    static constexpr float DWELL_SECONDS = 1.5f;

    bool initGL();
    void destroyGL();
    // Starts the emergence from the lamp (uv); quick = shorter animation when
    // returning from a game.
    void begin(glm::vec2 lampUv, float aspect, bool quick);
    // Returns the index of a portal that has just been selected, else -1.
    int update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    void render(Ui& ui, float aspect, float time);
    // Transition into the selected portal: t = seconds since selection.
    void renderZoom(Ui& ui, float aspect, float time, float t);
    static constexpr float ZOOM_SECONDS = 1.15f;

    bool ready() const { return elapsed_ > emergeEnd_; }
    int selected() const { return selected_; }
    int hovered() const;
    const Portal& portal(int i) const { return portals_[i]; }
    // Keyboard stand-in for testing.
    void forceSelect(int i);

private:
    void drawPortal(Ui& ui, const Portal& p, glm::vec2 centerPx, float radiusPx, float time, float flash, float alpha);
    std::array<Portal, 3> portals_;
    glm::vec2 lampUv_{0.5f};
    float elapsed_ = 0.0f, emergeEnd_ = 1.6f, emergeDuration_ = 1.1f;
    int selected_ = -1;
    float selectedAt_ = 0.0f;
    float emitAccumulator_ = 0.0f;
    GLuint program_ = 0, vao_ = 0, vbo_ = 0;
    struct {
        GLint screen, center, extent, radius, time, kind, rim, deep, accent, hover, flash, alpha, locked;
    } u_{};
};
