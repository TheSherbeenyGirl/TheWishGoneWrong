// Mini-game one: "I Want to Rich Rich".
//
// Egyptian coins and pound notes float in the mall. An open hand is a magnet:
// money near the palm flies to it and orbits it. Carry coins to the treasure
// chest and notes to the wallet; they snap in with a burst of gold. A fist
// (or losing the hand) drops what you carry. Deposit everything to win.
#pragma once

#include "gestures.h"

#include <glad/glad.h>
#include <glm/glm.hpp>

#include <array>
#include <string>
#include <vector>

class Ui;
class ParticleSystem;

class RichRichGame {
public:
    enum class Phase { Intro, Playing, Complete };
    enum class ItemState { Entering, Floating, Attracted, Falling, Depositing, Rejected };
    struct Item {
        bool active = false;
        bool coin = false;
        int noteType = 0;           // 0..4 = 10, 20, 50, 100, 200 EGP
        int value = 1;
        ItemState state = ItemState::Entering;
        glm::vec2 pos{0.5f}, vel{0.0f}, home{0.5f}, from{0.5f};
        float phase = 0.0f, flipSpeed = 2.0f, size = 0.04f;   // size: half height, height units
        float stateTime = 0.0f, cooldown = 0.0f, orbitAngle = 0.0f, magnetLost = 0.0f;
        int holder = -1, target = -1;
    };
    struct Target {
        glm::vec2 pos{0.5f};
        float radius = 0.1f;        // height units
        bool forCoins = true;
        float bounce = 0.0f, shake = 0.0f, highlight = 0.0f, fill = 0.0f;
        int count = 0;
    };

    static constexpr int TOTAL_ITEMS = 12;
    static constexpr float ATTRACT_RADIUS = 0.17f;
    static constexpr int MAX_CARRY = 4;

    bool initGL();
    void destroyGL();
    void reset(float aspect);          // back to the start screen
    void startPlaying();
    // Snap during the start or completion screen.
    void onSnap();
    void update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    // Behind the player's hand: targets and loose money.
    void renderBack(Ui& ui, float aspect, float time);
    // In front of the hand: carried money, magnet fields, HUD and overlays.
    void renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time);

    Phase phase() const { return phase_; }
    bool listensForSnap() const { return phase_ != Phase::Playing; }
    bool blocksSwipe(int hand) const;
    int deposited() const { return deposited_; }
    int pounds() const { return pounds_; }
    const std::vector<Item>& items() const { return items_; }
    const std::array<Target, 2>& targets() const { return targets_; }
    const DwellButton& button() const { return button_; }

private:
    void spawn(float aspect);
    void deposit(Item& item, Target& target, ParticleSystem& ps, float aspect);
    void drawMoney(const std::vector<const Item*>& list, float aspect, float time, bool glowing, Ui& ui);
    void drawTarget(Ui& ui, const Target& t, float time, bool wanted);
    void toast(const std::string& text);

    Phase phase_ = Phase::Intro;
    std::vector<Item> items_;
    std::vector<int> queue_;           // pending spawns: -1 coin, 0..4 note type
    std::array<Target, 2> targets_{};
    DwellButton button_;
    int deposited_ = 0, pounds_ = 0;
    float shownPounds_ = 0.0f, playTime_ = 0.0f, spawnTimer_ = 0.0f, phaseTime_ = 0.0f;
    float celebrate_ = 0.0f, counterPulse_ = 0.0f, aspect_ = 16.0f / 9.0f;
    std::array<float, 2> magnetHeld_{};
    struct Floater { glm::vec2 pos; std::string text; float age = 0.0f; glm::vec3 color; };
    std::vector<Floater> floaters_;
    std::string toast_;
    float toastTime_ = 10.0f;
    uint32_t rng_ = 0x1234567u;
    float rand01();

    GLuint moneyProgram_ = 0, moneyVao_ = 0, moneyQuadVbo_ = 0, moneyInstanceVbo_ = 0;
    GLuint propProgram_ = 0, propVao_ = 0, propVbo_ = 0;
    std::vector<float> instance_;
    std::vector<const Item*> drawList_;
};
