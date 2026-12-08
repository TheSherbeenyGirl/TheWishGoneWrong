// Centralized audio: sound effects, music, narrator voice.
//
// Every sound the game can play is a Cue. Each cue has ONE entry in the cue
// table (audio.cpp): its file name in assets/audio/, what it is for, which
// bus it plays on (SFX / Music / Voice), whether it loops, its cooldown, and
// whether it is essential. Drop a file with that name (.ogg or .wav) into
// assets/audio/ and it is used automatically; nothing in the C++ changes.
//
//  * Missing files never crash anything: the cue simply stays silent, and the
//    startup report lists every missing file (essential ones first).
//  * Files are decoded once at startup (music .ogg files are streamed).
//  * One-shots have per-cue cooldowns, so an event that fires every frame
//    still only sounds once.
//  * Music: setMusic() is idempotent (asking for the playing track does
//    nothing), switching tracks crossfades, and the narrator ducks it.
//  * A "protected" track (the ending song) is never cut by setMusic(); the
//    request waits until the song has finished.
//  * Mixing happens on a dedicated ALSA thread; the render loop never blocks.
#pragma once

#include <atomic>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

enum class Bus : uint8_t { Sfx = 0, Music = 1, Voice = 2 };

enum class Cue : int {
    // Main flow
    Snap, SmokeAppear, LampMaterialize, LampTouch, LampShake, LampAwaken, PortalsEmerge,
    // Portals and transitions
    PortalHover, PortalSelect, PortalLocked, PortalComingSoon, PortalUnlock, TransitionWhoosh, PortalEnter,
    SwipeHome, GameExit, ReturnPortals, GameComplete, UiHover, UiConfirm, UiInvalid,
    // RICH RICH
    RichServe, RichCoin, RichCash, RichWrong, RichHalfway, RichVictory,
    // CUTIE PATPOTI
    CutieAmbience, CutieHeart, CutieGolden, CutieWrong, CutieMilestone, CutieVictory,
    // THE FINAL TREAT and the ending
    TreatPickup, TreatPlace, TreatWrong, TreatStamp, TreatVictory, FinalCinematic, CertificateStamp,
    // Music
    MusicPortalWorld, MusicRich, MusicCutie, MusicFinalTreat, MusicEnding,
    // Narrator
    NarratorSummon, NarratorRichIntro, NarratorCutieIntro, NarratorTreatIntro, NarratorTreatUnlocked, NarratorEnding,
    Count,
    None = -1,
};

struct CueInfo {
    Cue cue;
    const char* name;        // file name without extension, in assets/audio/
    Bus bus;
    bool loop;
    bool essential;
    float cooldown;          // seconds between two plays of this cue
    float gain;              // base volume, 0..1
    const char* aliases;     // older file names still accepted (comma separated), or ""
    const char* group;       // manifest section
    const char* purpose;     // what it should sound like
    const char* trigger;     // when it plays
    const char* duration;    // suggested length
};

const CueInfo& cueInfo(Cue c);
const std::vector<CueInfo>& cueTable();
// Writes assets/audio/AUDIO_MANIFEST.md (or another path) from the cue table.
bool writeAudioManifest(const std::string& path);

class AudioManager {
public:
    AudioManager();
    ~AudioManager();
    // Loads every cue found in dir (default assets/audio, or $TWGW_AUDIO_DIR),
    // prints the found / missing report and starts the mixer thread.
    void init(const std::string& dir = "");
    void shutdown();

    // One-shot SFX or voice (respects the cue's cooldown). Returns false if
    // the cue is missing, on cooldown, or audio is unavailable.
    bool play(Cue c, float gain = 1.0f);
    // Narrator line: plays on the voice bus and ducks the music.
    bool narrate(Cue c) { return play(c); }
    // Looping ambience on the SFX bus (idempotent); stopLoop fades it out.
    void startLoop(Cue c, float fadeSeconds = 1.0f);
    void stopLoop(Cue c, float fadeSeconds = 1.0f);
    // Background music: crossfades to the cue (Cue::None = fade to silence).
    // Calling it every frame with the same cue is fine: nothing restarts.
    void setMusic(Cue c, float fadeSeconds = 1.5f, bool protect = false);
    // Temporarily lower (or restore) the music, e.g. during a cinematic.
    void setMusicDim(float level, float fadeSeconds = 0.6f);
    // Ends the protection of the ending song (only when the player chooses to
    // restart) and crossfades to next.
    void releaseProtected(Cue next, float fadeSeconds = 2.0f);
    void update(float dt);   // call once per frame (handles queued music)

    bool has(Cue c) const;
    float duration(Cue c) const;   // seconds, 0 if missing or streamed
    bool voiceActive() const { return voicesPlaying_.load() > 0; }
    Cue music() const { return musicTarget_; }
    bool musicProtected() const;
    void setVolume(Bus b, float v);
    float volume(Bus b) const { return busVolume_[size_t(b)].load(); }
    void toggleMute();
    bool muted() const { return muted_.load(); }
    // Number of times each music track was (re)started, for tests.
    int musicStarts(Cue c) const;

private:
    struct Clip;
    struct Voice;
    struct Command {
        enum Type { Play, Loop, StopCue, Music, Dim, Unprotect } type = Play;
        Cue cue = Cue::None;
        float gain = 1.0f, fade = 0.0f;
        bool protect = false;
    };
    void run();
    void mix(float* out, size_t frames);
    void send(const Command& c);

    std::string dir_;
    std::vector<std::shared_ptr<Clip>> clips_;
    std::array<std::chrono::steady_clock::time_point, size_t(Cue::Count)> lastPlayed_{};
    std::array<int, size_t(Cue::Count)> musicStarts_{};
    std::array<std::atomic<float>, 3> busVolume_;
    std::atomic<bool> muted_{false};
    std::atomic<int> voicesPlaying_{0};
    std::atomic<int> protectedPlaying_{0};
    std::atomic<int> protectedStarted_{0};
    bool protectWaiting_ = false;      // protected song sent, not yet picked up by the mixer
    int protectSentStarts_ = 0;
    Cue musicTarget_ = Cue::None;
    Cue musicPending_ = Cue::None;
    float pendingFade_ = 1.5f;
    bool pendingQueued_ = false;
    std::atomic<bool> available_{false};

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> commands_;
    bool stopping_ = false;
    std::thread worker_;
    // Mixer-thread state.
    std::vector<std::unique_ptr<Voice>> voices_;
    float duck_ = 1.0f, dim_ = 1.0f, dimTarget_ = 1.0f, dimRate_ = 2.0f;
};
