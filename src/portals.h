// The eight wish portals released by the lamp: emergence animation, hover and
// dwell selection with either hand, locked / coming-soon / completed states,
// the unlock animation, and one shader with a distinct identity per portal.
//
//   0 RICH RICH   playable      gold, spinning coins
//   1 CUTIE PATPOTI         playable      rose gold, orbiting hearts, bokeh
//   2 THE FINAL TREAT       locked until 0 and 1 are completed; arcane seals
//   3 SO WHAT?              coming soon   gym: hexagonal steel frame, dumbbell, heartbeat
//   4 TOXIC MASCULINITY      coming soon   toxic green, dripping rim, bubbles, hazard blades
//   5 G&D                   coming soon   neon vinyl record with an equalizer rim
//   6 INDIAN BRODER         coming soon   saffron and teal mandala with a petal rim
//   7 LEH?                  coming soon   football: pitch stripes, spinning ball, goal-net frame
#pragma once

#include "game_events.h"
#include "gestures.h"

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <array>
#include <string>

class Ui;
class ParticleSystem;

enum class PortalId { RichRich = 0, CutiePatpoti = 1, FinalTreat = 2, SoWhat = 3, ToxicMasculinity = 4, GandD = 5,
                      IndianBroder = 6, Leh = 7 };
enum class PortalState { Playable, Locked, ComingSoon };

struct Portal {
    PortalId id = PortalId::RichRich;
    std::string title, subtitle;
    PortalState state = PortalState::Playable;
    bool completed = false;
    glm::vec3 rim{1.0f}, deep{0.0f}, accent{1.0f};
    int kind = 0;               // shader identity (= index)
    glm::vec2 slot{0.5f};       // resting centre (uv)
    glm::vec2 pos{0.5f};        // current centre (uv)
    float baseRadius = 0.11f;   // height units
    float radius = 0.0f;        // current, height units
    float appear = 0.0f;        // 0..1 emergence
    float hover = 0.0f;         // smoothed highlight
    float progress = 0.0f;      // dwell selection 0..1
    float alpha = 1.0f;
    float touchTime = 0.0f;     // seconds a hand has rested on a non-playable portal
    float unlockTime = -1.0f;   // >= 0 while the unlock animation runs
    bool hovered = false;
    bool playable() const { return state == PortalState::Playable && unlockTime < 0.0f; }
};

class PortalManager {
public:
    static constexpr int COUNT = 8;
    static constexpr float DWELL_SECONDS = 1.5f;
    static constexpr float ZOOM_SECONDS = 1.15f;
    static constexpr float UNLOCK_SECONDS = 2.6f;
    static constexpr float UNLOCK_BURST_AT = 1.3f;

    bool initGL();
    void destroyGL();
    // Starts the emergence from the lamp (uv); quick = shorter animation when
    // returning from a game.
    void begin(glm::vec2 lampUv, float aspect, bool quick);
    // Returns the index of a portal that has just been selected, else -1.
    int update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    void render(Ui& ui, float aspect, float time);
    // Transition into the selected portal: t = seconds since the zoom began.
    void renderZoom(Ui& ui, float aspect, float time, float t);
    // Cinematic close-up of the selected portal (t = seconds, focus 0..1).
    void renderFocus(Ui& ui, float time, float t, float focus);

    void setState(PortalId id, PortalState s) { portals_[int(id)].state = s; }
    void setCompleted(PortalId id, bool c) { portals_[int(id)].completed = c; }
    // Plays the unlock animation on a locked portal; it becomes playable at the burst.
    void startUnlock(PortalId id);
    bool unlocking() const;
    // Lines that explain the lock, e.g. which games are still to be completed.
    void setLockHint(const std::string& line1, bool done1, const std::string& line2, bool done2);

    bool ready() const { return elapsed_ > emergeEnd_; }
    int selected() const { return selected_; }
    int hovered() const;
    const Portal& portal(int i) const { return portals_[i]; }
    EventQueue& events() { return events_; }
    // Keyboard stand-in for testing.
    void forceSelect(int i);

    // Audio-driven selection: when on, a playable portal is no longer chosen
    // by resting for DWELL_SECONDS. The caller drives its ring with
    // setProgress() (e.g. how far the portal's clip has played) and chooses it
    // with confirm(). Leaving the portal resets its progress at once.
    void setExternalDwell(bool on) { externalDwell_ = on; }
    void setProgress(int i, float progress);
    // Chooses a playable portal now (with the confirmation burst); false if it can't be.
    bool confirm(int i, float aspect, ParticleSystem& ps);

private:
    void drawPortal(Ui& ui, const Portal& p, glm::vec2 centerPx, float radiusPx, float time, float flash, float alpha);
    void layout(float aspect);
    std::array<Portal, COUNT> portals_;
    EventQueue events_;
    glm::vec2 lampUv_{0.5f};
    float elapsed_ = 0.0f, emergeEnd_ = 1.6f, emergeDuration_ = 1.1f, stagger_ = 0.1f;
    int selected_ = -1;
    bool externalDwell_ = false;
    void selectWithBurst(int i, float aspect, ParticleSystem& ps);
    float selectedAt_ = 0.0f;
    float emitAccumulator_ = 0.0f;
    std::string hint1_, hint2_;
    bool hintDone1_ = false, hintDone2_ = false;
    GLuint program_ = 0, vao_ = 0, vbo_ = 0;
    struct {
        GLint screen, center, extent, radius, time, kind, rim, deep, accent, hover, flash, alpha, locked;
    } u_{};
};
