// Events the mini-games and portals report. They never play sounds
// themselves: model_viewer.cpp drains these queues each frame and maps them to
// audio cues in one place, so all audio decisions stay centralized.
#pragma once

#include <array>

enum class GameEvent {
    // Shared
    ButtonHover,      // a hand started resting on a START / AGAIN button
    ButtonConfirm,    // the button's dwell completed
    // RICH RICH
    RichServe, RichCoin, RichCash, RichWrong, RichHalfway, RichVictory,
    // CUTIE PATPOTI
    CutieHeart, CutieGolden, CutieWrong, CutieMilestone, CutieVictory,
    // THE FINAL TREAT
    TreatPickup, TreatPlace, TreatWrong, TreatStamp, TreatVictory,
    // Portals
    PortalsEmerge, PortalHover, PortalLockedTouch, PortalComingSoonTouch, PortalSelected, PortalUnlocked,
};

// Fixed-size queue: pushing never allocates; overflow drops the event.
struct EventQueue {
    std::array<GameEvent, 32> items{};
    int count = 0;
    void push(GameEvent e) { if (count < int(items.size())) items[count++] = e; }
    void clear() { count = 0; }
    const GameEvent* begin() const { return items.data(); }
    const GameEvent* end() const { return items.data() + count; }
};
