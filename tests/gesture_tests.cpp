// Tests for the gesture classifier, swipe-up detector and dwell buttons,
// driven by synthetic 21-point hands at 60 Hz. No window, GPU or phone needed.
#include "gestures.h"

#include <cmath>
#include <cstdio>
#include <functional>

namespace {
int failures = 0, checks = 0;
void check(bool ok, const char* what) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", what); }
    else std::printf("ok:   %s\n", what);
}
constexpr float ASPECT = 16.0f / 9.0f;
constexpr float DT = 1.0f / 60.0f;
constexpr float SIZE = 0.11f;

HandSample sample(glm::vec2 c, HandPose pose, float jitter = 0.0f, int frame = 0) {
    HandSample s;
    s.present = true;
    s.confidence = 0.9f;
    s.lm = makeSyntheticHand(c, SIZE, ASPECT, pose);
    if (jitter > 0.0f)
        for (int i = 0; i < 21; ++i) {
            const float a = std::sin(float(frame * 31 + i * 17) * 1.3f), b = std::cos(float(frame * 13 + i * 7) * 2.1f);
            s.lm[i].x += a * jitter;
            s.lm[i].y += b * jitter;
        }
    return s;
}

// Runs a palm path through tracker + detector; returns how many swipes fired.
int runSwipe(const std::function<glm::vec2(float)>& path, float seconds, HandPose pose = HandPose::Open,
             float jitter = 0.0f, bool blocked = false) {
    GestureTracker tracker;
    SwipeUpDetector swipe;
    int fired = 0;
    for (int f = 0; f * DT < seconds; ++f) {
        const float t = float(f) * DT;
        tracker.update(sample(path(t), pose, jitter, f), ASPECT, DT);
        const HandState& s = tracker.state();
        const bool eligible = s.present && !s.pinching && !blocked;
        if (swipe.update(double(t), s.present, s.palm, eligible, ASPECT)) ++fired;
    }
    return fired;
}
}  // namespace

int main() {
    // ---- Pose classification
    {
        GestureTracker t;
        for (int f = 0; f < 10; ++f) t.update(sample({0.5f, 0.5f}, HandPose::Open), ASPECT, DT);
        check(t.state().open && !t.state().pinching && !t.state().fist, "open hand reads as open");
        check(t.state().magnet, "open hand attracts money (magnet)");
    }
    {
        GestureTracker t;
        for (int f = 0; f < 10; ++f) t.update(sample({0.5f, 0.5f}, HandPose::Fist), ASPECT, DT);
        check(t.state().fist && !t.state().open && !t.state().pinching, "fist reads as fist, not pinch");
    }
    {
        GestureTracker t;
        bool started = false;
        for (int f = 0; f < 10; ++f) t.update(sample({0.5f, 0.5f}, HandPose::Open), ASPECT, DT);
        for (int f = 0; f < 10; ++f) { t.update(sample({0.5f, 0.5f}, HandPose::Pinch), ASPECT, DT); started |= t.state().pinchStarted; }
        check(t.state().pinching && started, "pinch is detected with a start event");
        bool released = false;
        for (int f = 0; f < 10; ++f) { t.update(sample({0.5f, 0.5f}, HandPose::Open), ASPECT, DT); released |= t.state().pinchReleased; }
        check(!t.state().pinching && released, "opening the fingers releases the pinch");
    }
    {   // Pinch survives a 1-frame open flicker (debounce).
        GestureTracker t;
        for (int f = 0; f < 10; ++f) t.update(sample({0.5f, 0.5f}, HandPose::Pinch), ASPECT, DT);
        t.update(sample({0.5f, 0.5f}, HandPose::Open), ASPECT, DT);
        t.update(sample({0.5f, 0.5f}, HandPose::Pinch), ASPECT, DT);
        check(t.state().pinching, "a one-frame flicker does not drop a pinch");
    }
    {   // Short tracking dropouts keep the hand present.
        GestureTracker t;
        for (int f = 0; f < 10; ++f) t.update(sample({0.5f, 0.5f}, HandPose::Open), ASPECT, DT);
        for (int f = 0; f < 6; ++f) t.update(HandSample{}, ASPECT, DT);
        check(t.state().present, "hand stays present through a 0.1 s dropout");
        for (int f = 0; f < 20; ++f) t.update(HandSample{}, ASPECT, DT);
        check(!t.state().present, "hand is gone after a long dropout");
    }

    // ---- Swipe up
    auto line = [](glm::vec2 a, glm::vec2 b, float t0, float dur) {
        return [=](float t) { const float u = std::fmin(std::fmax((t - t0) / dur, 0.0f), 1.0f); return a + (b - a) * u; };
    };
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 0.35f), 2.0f) == 1, "fast upward swipe triggers once");
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 0.35f), 2.0f, HandPose::Open, 0.004f) == 1,
          "swipe with landmark jitter still triggers once");
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 2.0f), 3.0f) == 0, "slow upward drift does not trigger");
    check(runSwipe(line({0.5f, 0.55f}, {0.5f, 0.12f}, 0.5f, 0.3f), 2.0f) == 0, "swipe starting mid-screen does not trigger");
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.50f}, 0.5f, 0.25f), 2.0f) == 0, "short upward flick does not trigger");
    check(runSwipe(line({0.15f, 0.85f}, {0.85f, 0.15f}, 0.5f, 0.35f), 2.0f) == 0, "diagonal sweep does not trigger");
    check(runSwipe(line({0.5f, 0.12f}, {0.5f, 0.85f}, 0.5f, 0.35f), 2.0f) == 0, "downward swipe does not trigger");
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 0.35f), 2.0f, HandPose::Pinch) == 0,
          "swipe while pinching does not trigger");
    check(runSwipe(line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 0.35f), 2.0f, HandPose::Open, 0.0f, true) == 0,
          "swipe while carrying (blocked) does not trigger");
    {   // Two swipes 0.6 s apart: the cooldown suppresses the second.
        auto twice = [&](float t) {
            if (t < 1.1f) return line({0.5f, 0.85f}, {0.5f, 0.12f}, 0.5f, 0.3f)(t);
            if (t < 1.2f) return line({0.5f, 0.12f}, {0.5f, 0.85f}, 1.1f, 0.1f)(t);
            return line({0.5f, 0.85f}, {0.5f, 0.12f}, 1.25f, 0.3f)(t);
        };
        check(runSwipe(twice, 2.0f) == 1, "cooldown blocks an immediate second swipe");
    }
    {   // Hand waving up and down in the play area (money collecting) never triggers.
        auto wave = [](float t) { return glm::vec2(0.5f + 0.25f * std::sin(t * 2.0f), 0.48f + 0.14f * std::sin(t * 5.0f)); };
        check(runSwipe(wave, 8.0f) == 0, "waving inside the play area never triggers");
    }

    // ---- Dwell button
    {
        DwellButton b;
        b.center = {0.5f, 0.5f};
        b.radius = 0.08f;
        b.dwellSeconds = 1.0f;
        GestureTracker t;
        int fired = 0;
        for (int f = 0; f < 120; ++f) {   // hand already on the button when it appears: not armed
            t.update(sample(b.center, HandPose::Open), ASPECT, DT);
            if (b.update(DT, &t.state(), 1, ASPECT)) ++fired;
        }
        check(fired == 0, "dwell button ignores a hand that was already on it");
        for (int f = 0; f < 20; ++f) { t.update(sample({0.15f, 0.8f}, HandPose::Open), ASPECT, DT); b.update(DT, &t.state(), 1, ASPECT); }
        float firedAt = -1.0f;
        for (int f = 0; f < 120; ++f) {
            t.update(sample(b.center, HandPose::Open), ASPECT, DT);
            if (b.update(DT, &t.state(), 1, ASPECT) && firedAt < 0.0f) firedAt = float(f) * DT;
        }
        check(firedAt > 0.85f && firedAt < 1.4f, "dwell button fires after about its dwell time");
    }

    std::printf("\n%d/%d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
