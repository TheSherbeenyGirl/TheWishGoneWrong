// Mini-game three: "THE FINAL TREAT" - Beheeg helps Mared finish his certificate.
//
// Magic seals float in a violet arcane veil over the camera. The part of the
// certificate being completed is shown at the top as a row of seals. Pinch a
// seal to grab it, carry it to its numbered circle and let go: it snaps in.
// Correct seals light up and are joined by flowing energy; a wrong seal shakes
// and drifts away. Three parts (the name, the signatures, the official seal)
// complete Mared's certificate. Unlocked only after the first two wishes.
#pragma once

#include "game_events.h"
#include "gestures.h"

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <array>
#include <string>
#include <vector>

class Ui;
class ParticleSystem;

class FinalTreatGame {
public:
    enum class Phase { Intro, Playing, Casting, Complete };
    enum class RuneState { Floating, Held, Snapping, Placed, Rejected };
    struct Rune {
        bool active = false;
        int glyph = 0;
        RuneState state = RuneState::Floating;
        glm::vec2 pos{0.5f}, vel{0.0f}, home{0.5f}, from{0.5f};
        float phase = 0.0f, stateTime = 0.0f, cooldown = 0.0f, glow = 0.0f, shake = 0.0f;
        int holder = -1, slot = -1;
    };
    struct Slot {
        glm::vec2 pos{0.5f};
        int glyph = 0;           // rune that belongs here
        int rune = -1;           // index of the rune sitting in it
        bool correct = false;
        float flash = 0.0f, wrong = 0.0f, preview = 0.0f, lit = 0.0f;
    };

    static constexpr int GLYPH_COUNT = 10;
    static constexpr int ROUNDS = 3;
    static constexpr float GRAB_RADIUS = 0.085f;
    static constexpr float SNAP_RADIUS = 0.085f;

    bool initGL();
    void destroyGL();
    void reset(float aspect);
    void startPlaying();
    void onSnap();
    void update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    // Arcane veil over the camera image (drawn right after the camera feed).
    void renderBackdrop(Ui& ui, float aspect, float time);
    // Slots, beams and loose runes (behind the player's hand).
    void renderBack(Ui& ui, float aspect, float time);
    // Held runes, pinch cursors, HUD and overlays.
    void renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time);

    Phase phase() const { return phase_; }
    float phaseTime() const { return phaseTime_; }
    // When set, completing the game leads into the finale: no AGAIN button.
    bool finale = true;
    EventQueue& events() { return events_; }
    bool listensForSnap() const { return phase_ == Phase::Intro || (phase_ == Phase::Complete && !finale); }
    bool blocksSwipe(int hand) const;
    int round() const { return round_; }
    const std::vector<Rune>& runes() const { return runes_; }
    const std::vector<Slot>& slots() const { return slots_; }
    const DwellButton& button() const { return button_; }
    static const char* glyphName(int glyph);

private:
    void startRound(float aspect);
    void place(Rune& r, int runeIndex, Slot& s, ParticleSystem& ps, float aspect);
    void release(Rune& r, int runeIndex, float aspect);
    void drawRune(Ui& ui, glm::vec2 centerPx, float radiusPx, int glyph, glm::vec3 color, float glow, float stone,
                  float alpha, float time);
    void drawBeam(Ui& ui, glm::vec2 a, glm::vec2 b, float width, glm::vec3 color, float intensity, float time);
    void toast(const std::string& text);
    float rand01();

    Phase phase_ = Phase::Intro;
    int round_ = 0;
    std::vector<Rune> runes_;
    std::vector<Slot> slots_;
    DwellButton button_;
    EventQueue events_;
    bool buttonWasHovered_ = false;
    float phaseTime_ = 0.0f, castTime_ = 0.0f, aspect_ = 16.0f / 9.0f;
    std::array<float, 2> pinchLost_{};
    std::string toast_;
    float toastTime_ = 10.0f;
    uint32_t rng_ = 0x2468ACEu;
    GLuint runeProgram_ = 0, backdropProgram_ = 0, beamProgram_ = 0, vao_ = 0, vbo_ = 0;
};
