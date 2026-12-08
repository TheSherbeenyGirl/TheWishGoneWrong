#include "gestures.h"

#include <algorithm>
#include <cmath>

float aspectDistance(glm::vec2 a, glm::vec2 b, float aspect) {
    return glm::length(glm::vec2((a.x - b.x) * aspect, a.y - b.y));
}

void GestureTracker::update(const HandSample& sample, float aspect, float dt, const GestureParams& params) {
    s_.pinchStarted = s_.pinchReleased = false;
    s_.fresh = false;
    if (!sample.present) {
        s_.lostFor += dt;
        if (s_.present && s_.lostFor > params.lostGrace) {
            s_.present = false;
            s_.presentFor = 0.0f;
            if (s_.pinching) { s_.pinching = false; s_.pinchReleased = true; }
            s_.open = s_.fist = s_.magnet = false;
            pendingSince_ = 0.0f;
        }
        return;
    }
    s_.presentFor = s_.present ? s_.presentFor + dt : 0.0f;
    s_.present = true;
    s_.fresh = true;
    s_.lostFor = 0.0f;
    s_.lm = sample.lm;
    auto P = [&](int i) { return glm::vec2(sample.lm[i].x * aspect, sample.lm[i].y); };
    auto uv = [&](int i) { return glm::vec2(sample.lm[i].x, sample.lm[i].y); };
    s_.palm = (uv(0) + uv(5) + uv(9) + uv(13) + uv(17)) / 5.0f;
    s_.indexTip = uv(8);
    s_.pinchPoint = (uv(4) + uv(8)) * 0.5f;
    s_.palmSize = std::max(glm::length(P(9) - P(0)), 1e-3f);
    s_.pinchRatio = glm::length(P(4) - P(8)) / s_.palmSize;

    // A finger is extended when its tip is clearly farther from the wrist
    // than its middle joint; a ratio keeps this independent of hand size.
    constexpr int tips[] = {8, 12, 16, 20};
    constexpr int pips[] = {6, 10, 14, 18};
    int extended = 0;
    for (int f = 0; f < 4; ++f)
        if (glm::length(P(tips[f]) - P(0)) > glm::length(P(pips[f]) - P(0)) * 1.12f) ++extended;
    s_.extendedFingers = extended;

    const bool want = s_.pinching ? s_.pinchRatio < params.pinchOff : s_.pinchRatio < params.pinchOn;
    if (want != s_.pinching) {
        pendingSince_ += dt;
        if (pendingSince_ >= params.pinchDebounce) {
            s_.pinching = want;
            (want ? s_.pinchStarted : s_.pinchReleased) = true;
            pendingSince_ = 0.0f;
        }
    } else {
        pendingSince_ = 0.0f;
    }
    s_.open = extended >= 3 && !s_.pinching;
    s_.fist = extended <= 1;
    s_.magnet = extended >= 2;
}

bool SwipeUpDetector::update(double now, bool present, glm::vec2 palm, bool eligible, float aspect,
                             const SwipeParams& P) {
    progress_ = 0.0f;
    if (!present || !eligible) {
        count_ = 0;
        return false;
    }
    if (now - lastSample_ > 0.2) count_ = 0;   // tracking gap: start over
    lastSample_ = now;
    buf_[head_] = {now, palm};
    head_ = (head_ + 1) % N;
    count_ = std::min(count_ + 1, N);
    if (now - lastTrigger_ < P.cooldown) return false;

    auto at = [&](size_t back) -> const Sample& { return buf_[(head_ + N - 1 - back) % N]; };
    const Sample& cur = at(0);
    float maxYNewer = cur.p.y;
    float best = 0.0f;
    for (size_t k = 1; k < count_; ++k) {
        const Sample& s = at(k);
        const double duration = cur.t - s.t;
        if (duration > P.maxDuration) break;
        // Going forward from s, the palm may never drop back by more than the
        // allowed wobble; once that fails no older start can be valid either.
        if (maxYNewer - s.p.y > P.maxBacktrack) break;
        maxYNewer = std::max(maxYNewer, s.p.y);
        const float dy = s.p.y - cur.p.y;
        if (dy <= 0.0f) continue;
        const float dx = std::abs(cur.p.x - s.p.x) * aspect;
        if (s.p.y >= P.startBelow - 0.05f && dx <= P.maxSideways * dy)
            best = std::max(best, dy / P.minTravel);
        if (s.p.y < P.startBelow || cur.p.y > P.endAbove || dy < P.minTravel) continue;
        if (duration < P.minDuration || dy / float(duration) < P.minSpeed) continue;
        if (dx > P.maxSideways * dy) continue;
        lastTrigger_ = now;
        count_ = 0;
        progress_ = 1.0f;
        return true;
    }
    progress_ = std::clamp(best, 0.0f, 1.0f);
    return false;
}

bool DwellButton::update(float dt, const HandState* hands, size_t handCount, float aspect, bool enabled) {
    bool inside = false;
    for (size_t i = 0; i < handCount; ++i) {
        const HandState& h = hands[i];
        if (!h.present) continue;
        const float d = std::min(aspectDistance(h.palm, center, aspect), aspectDistance(h.indexTip, center, aspect));
        if (d < radius * (hovered ? 1.3f : 1.0f)) inside = true;
    }
    if (!inside) armed = true;
    hovered = inside && armed && enabled;
    hover += ((hovered ? 1.0f : 0.0f) - hover) * (1.0f - std::exp(-dt * 10.0f));
    if (hovered) progress += dt / dwellSeconds;
    else progress = std::max(0.0f, progress - dt * 1.6f);
    if (progress >= 1.0f) {
        progress = 0.0f;
        armed = false;
        return true;
    }
    return false;
}

namespace {
// Landmarks of a right hand, palm towards the camera, in units of the
// wrist->middle-knuckle length with y pointing to the fingers.
using Pose = std::array<glm::vec2, 21>;
const Pose OPEN = {{{0, 0}, {-0.35f, 0.25f}, {-0.6f, 0.5f}, {-0.8f, 0.75f}, {-0.95f, 0.95f},
                    {-0.3f, 0.95f}, {-0.35f, 1.35f}, {-0.38f, 1.6f}, {-0.4f, 1.82f},
                    {0, 1.0f}, {0, 1.45f}, {0, 1.72f}, {0, 1.95f},
                    {0.27f, 0.95f}, {0.3f, 1.35f}, {0.32f, 1.6f}, {0.33f, 1.8f},
                    {0.5f, 0.85f}, {0.58f, 1.15f}, {0.62f, 1.35f}, {0.65f, 1.52f}}};
const Pose FIST = {{{0, 0}, {-0.35f, 0.25f}, {-0.55f, 0.45f}, {-0.4f, 0.6f}, {-0.1f, 0.55f},
                    {-0.3f, 0.95f}, {-0.33f, 1.2f}, {-0.3f, 0.98f}, {-0.28f, 0.82f},
                    {0, 1.0f}, {0, 1.25f}, {0.0f, 1.02f}, {0.0f, 0.85f},
                    {0.27f, 0.95f}, {0.28f, 1.18f}, {0.27f, 0.98f}, {0.26f, 0.82f},
                    {0.5f, 0.85f}, {0.52f, 1.05f}, {0.5f, 0.9f}, {0.48f, 0.78f}}};
const Pose PINCH = {{{0, 0}, {-0.35f, 0.25f}, {-0.58f, 0.55f}, {-0.66f, 0.92f}, {-0.64f, 1.24f},
                     {-0.3f, 0.95f}, {-0.38f, 1.3f}, {-0.52f, 1.38f}, {-0.62f, 1.3f},
                     {0, 1.0f}, {0, 1.45f}, {0, 1.72f}, {0, 1.95f},
                     {0.27f, 0.95f}, {0.3f, 1.35f}, {0.32f, 1.6f}, {0.33f, 1.8f},
                     {0.5f, 0.85f}, {0.58f, 1.15f}, {0.62f, 1.35f}, {0.65f, 1.52f}}};
const Pose SNAP = {{{0, 0}, {-0.35f, 0.25f}, {-0.55f, 0.55f}, {-0.45f, 0.95f}, {-0.3f, 1.33f},
                    {-0.3f, 0.95f}, {-0.35f, 1.35f}, {-0.38f, 1.6f}, {-0.4f, 1.82f},
                    {0, 1.0f}, {0, 1.4f}, {-0.15f, 1.5f}, {-0.28f, 1.4f},
                    {0.27f, 0.95f}, {0.28f, 1.2f}, {0.27f, 1.0f}, {0.26f, 0.85f},
                    {0.5f, 0.85f}, {0.52f, 1.05f}, {0.5f, 0.9f}, {0.48f, 0.78f}}};
const Pose& poseTable(HandPose p) {
    switch (p) {
        case HandPose::Fist: return FIST;
        case HandPose::Pinch: return PINCH;
        case HandPose::SnapPinch: return SNAP;
        default: return OPEN;
    }
}
}  // namespace

Landmarks makeSyntheticHand(glm::vec2 center, float size, float aspect, HandPose a, HandPose b, float blend,
                            float tilt) {
    const Pose& pa = poseTable(a);
    const Pose& pb = poseTable(b);
    const float c = std::cos(tilt), s = std::sin(tilt);
    Landmarks out{};
    for (int i = 0; i < 21; ++i) {
        glm::vec2 l = glm::mix(pa[i], pb[i], std::clamp(blend, 0.0f, 1.0f)) - glm::vec2(0.0f, 0.75f);
        l = glm::vec2(c * l.x - s * l.y, s * l.x + c * l.y);
        out[i] = glm::vec3(center.x + l.x * size / aspect, center.y - l.y * size, 0.0f);
    }
    return out;
}
