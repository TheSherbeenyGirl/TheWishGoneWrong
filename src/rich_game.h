// Mini-game one: "RICH RICH".
//
// A cashier in the mall hands out Egyptian money one piece at a time. Your
// hand is a force: a fist pulls the money toward it, an open hand pushes it
// away. Steer coins into the treasure chest and notes into the wallet; they
// snap in with a burst of gold and the cashier serves the next piece. Both
// hands work, and their forces add up. Deposit everything to win.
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

class RichRichGame {
public:
    enum class Phase { Intro, Playing, Complete };
    // Entering: rising out of the cashier. Live: moved by your hand forces.
    enum class ItemState { Entering, Live, Depositing };
    struct Item {
        bool active = false;
        bool coin = false;
        int noteType = 0;           // 0..4 = 10, 20, 50, 100, 200 EGP
        int value = 1;
        ItemState state = ItemState::Entering;
        glm::vec2 pos{0.5f}, vel{0.0f}, from{0.5f};
        float phase = 0.0f, flipSpeed = 2.0f, size = 0.04f;   // size: half height, height units
        float stateTime = 0.0f, cooldown = 0.0f, shake = 0.0f;
        int target = -1;
    };
    struct Target {
        glm::vec2 pos{0.5f};
        float radius = 0.1f;        // height units
        bool forCoins = true;
        float bounce = 0.0f, shake = 0.0f, highlight = 0.0f, fill = 0.0f;
        int count = 0;
    };

    static constexpr int TOTAL_ITEMS = 12;
    static constexpr float FORCE_RADIUS = 0.42f;   // height units: how far a hand's force reaches
    static constexpr float HOLD_RADIUS = 0.05f;    // a fist this close holds the money steady
    static const glm::vec2 CASHIER;                // where the money comes out (uv)

    // Force one hand puts on the money right now: >0 pulling (fist), <0
    // pushing (open hand), 0 none. Exposed for the HUD and the autoplay bot.
    float handForce(const HandState& hand) const;

    bool initGL();
    void destroyGL();
    void reset(float aspect);          // back to the start screen
    void startPlaying();
    // Snap during the start or completion screen.
    void onSnap();
    void update(float dt, const HandState* hands, size_t handCount, float aspect, float time, ParticleSystem& ps);
    // Behind the player's hand: targets and loose money.
    void renderBack(Ui& ui, float aspect, float time);
    // In front of the hand: the moving money, force fields, HUD and overlays.
    void renderFront(Ui& ui, const HandState* hands, size_t handCount, float aspect, float time);

    Phase phase() const { return phase_; }
    float phaseTime() const { return phaseTime_; }
    EventQueue& events() { return events_; }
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
    void drawCashier(Ui& ui, float time);
    Item* current();
    void toast(const std::string& text);

    Phase phase_ = Phase::Intro;
    std::vector<Item> items_;
    std::vector<int> queue_;           // pending spawns: -1 coin, 0..4 note type
    std::array<Target, 2> targets_{};
    DwellButton button_;
    int deposited_ = 0, pounds_ = 0;
    EventQueue events_;
    bool buttonWasHovered_ = false;
    float shownPounds_ = 0.0f, playTime_ = 0.0f, spawnTimer_ = 0.0f, phaseTime_ = 0.0f;
    float celebrate_ = 0.0f, counterPulse_ = 0.0f, aspect_ = 16.0f / 9.0f;
    std::array<float, 2> force_{};     // per hand, smoothed: + pull, - push
    float nextTimer_ = 0.0f;           // pause before the cashier serves the next piece
    float cashierPulse_ = 0.0f;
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
