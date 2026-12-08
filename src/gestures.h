// Hand gesture classification from the 21 MediaPipe landmarks of each hand.
// Pure logic (no OpenGL), so it can be tested without a window or a phone.
//
// All positions are screen uv (0..1, y down). Distances that must be
// isotropic are measured in screen-height units with x multiplied by aspect.
#pragma once

#include <glm/glm.hpp>

#include <array>
#include <cstddef>

using Landmarks = std::array<glm::vec3, 21>;

struct HandSample {
    bool present = false;
    float confidence = 0.0f;
    Landmarks lm{};
};

struct HandState {
    bool present = false;          // tracked right now (with a short dropout grace)
    bool fresh = false;            // landmarks updated this frame
    glm::vec2 palm{0.5f};          // palm centre
    glm::vec2 indexTip{0.5f};
    glm::vec2 pinchPoint{0.5f};    // midpoint of thumb and index tips
    float palmSize = 0.1f;         // wrist -> middle-finger knuckle, height units
    float pinchRatio = 1.0f;       // thumb-index gap / palm size
    bool pinching = false;
    bool pinchStarted = false;     // edge events, valid for one frame
    bool pinchReleased = false;
    int extendedFingers = 0;       // index..pinky
    bool open = false;             // 3+ fingers out, not pinching
    bool fist = false;             // at most 1 finger out
    bool magnet = false;           // open enough to attract (2+ fingers out)
    float presentFor = 0.0f;       // seconds tracked continuously
    float lostFor = 0.0f;          // seconds since last seen
    Landmarks lm{};
};

// Tunable thresholds.
struct GestureParams {
    float pinchOn = 0.32f;         // ratio below which a pinch starts
    float pinchOff = 0.48f;        // ratio above which it ends (hysteresis)
    float pinchDebounce = 0.045f;  // seconds a change must persist
    float lostGrace = 0.18f;       // seconds a hand may drop out and still count
};

class GestureTracker {
public:
    void update(const HandSample& sample, float aspect, float dt, const GestureParams& params = {});
    const HandState& state() const { return s_; }
    void reset() { s_ = HandState{}; pendingSince_ = 0.0f; }

private:
    HandState s_;
    float pendingSince_ = 0.0f;   // how long the opposite pinch condition has held
};

// Upward swipe of the palm from the lower part of the view to the upper part.
// Intentional swipes are separated from ordinary movement by travel
// distance, speed, straightness and a cooldown.
struct SwipeParams {
    float startBelow = 0.58f;      // palm must start below this y
    float endAbove = 0.30f;        // ... and reach above this y
    float minTravel = 0.30f;       // height units
    float maxDuration = 0.65f;     // seconds from start to end
    float minDuration = 0.07f;
    float minSpeed = 0.80f;        // average upward speed, heights / s
    float maxSideways = 0.75f;     // |dx| / dy
    float maxBacktrack = 0.06f;    // allowed downward wobble during the swipe
    float cooldown = 1.3f;
};

class SwipeUpDetector {
public:
    // eligible=false (pinching, carrying an object, ...) cancels any swipe in
    // progress. Returns true once when a swipe completes.
    bool update(double now, bool present, glm::vec2 palm, bool eligible, float aspect,
                const SwipeParams& params = {});
    // 0..1 progress of a swipe that is under way (for the on-screen hint).
    float progress() const { return progress_; }
    void reset() { count_ = 0; progress_ = 0.0f; }

private:
    struct Sample { double t; glm::vec2 p; };
    static constexpr size_t N = 96;
    std::array<Sample, N> buf_{};
    size_t head_ = 0, count_ = 0;
    double lastTrigger_ = -100.0, lastSample_ = -100.0;
    float progress_ = 0.0f;
};

// A round target the player rests a hand on to press it.
struct DwellButton {
    glm::vec2 center{0.5f};
    float radius = 0.08f;          // height units
    float dwellSeconds = 1.1f;
    float progress = 0.0f;         // 0..1
    float hover = 0.0f;            // smoothed 0..1 highlight
    bool hovered = false;
    bool armed = false;            // a hand must first be seen outside it
    // Returns true once when the dwell completes.
    bool update(float dt, const HandState* hands, size_t handCount, float aspect, bool enabled = true);
    void reset() { progress = 0.0f; hover = 0.0f; hovered = false; armed = false; }
};

float aspectDistance(glm::vec2 a, glm::vec2 b, float aspect);

// Synthetic hands for automated tests and the autoplay demo.
enum class HandPose { Open = 0, Fist = 1, Pinch = 2, SnapPinch = 3 };
// center = palm centre (uv); size = wrist->middle knuckle length (height units).
Landmarks makeSyntheticHand(glm::vec2 center, float size, float aspect, HandPose a, HandPose b = HandPose::Open,
                            float blend = 0.0f, float tiltRadians = 0.0f);
