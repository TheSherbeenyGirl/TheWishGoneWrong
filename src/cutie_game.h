// Mini-game two: "CUTIE PATPOTI" - win her heart.
//
// Hearts float up through a dreamy rose-gold haze over the camera. Touch the
// pink hearts with a fingertip (either hand, both work at once) to fill
// the love meter. Golden hearts are rare and worth more. Cracked, broken
// hearts must be avoided: touching one drains the meter a little. Fill the
// meter to win.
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

class CutiePatpotiGame {
public:
    enum class Phase { Intro, Playing, Complete };
    enum class HeartKind { Pink, Golden, Broken };
    struct Heart {
        bool active = false;
        HeartKind kind = HeartKind::Pink;
        glm::vec2 pos{0.5f}, vel{0.0f};
        float size = 0.05f;          // half height, height units
        float phase = 0.0f, age = 0.0f;
        float pop = -1.0f;           // >= 0 while the pop / crack animation plays
    };

    static constexpr int GOAL = 14;
    static constexpr float TOUCH_RADIUS = 0.035f;   // added to the heart's size

    bool initGL();
    void destroyGL();
    void reset(float aspect);
    void startPlaying();
    void onSnap();
    void update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    void renderBackdrop(Ui& ui, float aspect, float time);   // rose haze over the camera
    void renderBack(Ui& ui, float aspect, float time);       // hearts
    void renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time);

    Phase phase() const { return phase_; }
    float phaseTime() const { return phaseTime_; }
    bool listensForSnap() const { return phase_ != Phase::Playing; }
    bool blocksSwipe(int) const { return false; }
    int love() const { return love_; }
    const std::vector<Heart>& hearts() const { return hearts_; }
    const DwellButton& button() const { return button_; }
    EventQueue& events() { return events_; }

private:
    void spawn();
    void drawHeart(Ui& ui, glm::vec2 c, float sizePx, int kind, float pop, float glow, float time, float alpha);
    void toast(const std::string& text);
    float rand01();

    Phase phase_ = Phase::Intro;
    std::vector<Heart> hearts_;
    DwellButton button_;
    EventQueue events_;
    int love_ = 0, caught_ = 0, spawned_ = 0;
    float shownLove_ = 0.0f, phaseTime_ = 0.0f, spawnTimer_ = 0.0f, playTime_ = 0.0f, celebrate_ = 0.0f;
    float meterPulse_ = 0.0f, meterHurt_ = 0.0f, aspect_ = 16.0f / 9.0f;
    bool buttonWasHovered_ = false;
    std::string toast_;
    float toastTime_ = 10.0f;
    uint32_t rng_ = 0x51A7E5u;
    GLuint heartProgram_ = 0, backdropProgram_ = 0, vao_ = 0, vbo_ = 0;
};
