// Centralized audio: sound effects, music and the portal clips.
//
// Every sound the game can play is a Cue. Each cue has ONE entry in the cue
// table (audio.cpp): its file name in assets/audio/, what it is for, which
// bus it plays on (SFX / Music / Voice), whether it loops, its cooldown, and
// whether it is essential. Drop a file with that name (.ogg or .wav) into
// assets/audio/ and it is used automatically; nothing in the C++ changes.
// M4A / MP3 / FLAC are converted to .ogg next to the original at build time
// (tools/convert_audio.sh); an unconverted one is reported, never ignored.
//
//  * Missing files never crash anything: the cue simply stays silent, and the
//    startup report lists every missing file (essential ones first).
//  * Sound effects and voice lines are decoded once at startup; music (.ogg
//    and .wav) is streamed from disk while it plays.
//  * Music can start at an offset (CueInfo::startAt, e.g. skip a 10 s intro);
//    loops return to that offset. A track too short for its offset starts at 0.
//  * Portal clips play on one exclusive channel: starting one stops the other,
//    and the game can ask how far it has played and whether it finished.
//  * One-shots have per-cue cooldowns, so an event that fires every frame
//    still only sounds once.
//  * Music: setMusic() is idempotent (asking for the playing track does
//    nothing), switching tracks crossfades, and a portal clip ducks it.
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
    Snap, SmokeAppear, LampMaterialize, LampTouch, LampShake, LampAwaken, PortalsEmerge, LampHum, LampRub,
    // Portals and transitions
    PortalHover, PortalSelect, PortalLocked, PortalComingSoon, PortalUnlock, TransitionWhoosh, PortalEnter,
    SwipeHome, GameExit, ReturnPortals, GameComplete, UiHover, UiConfirm, UiInvalid,
    // RICH RICH
    RichServe, RichCoin, RichCash, RichWrong, RichHalfway, RichVictory,
    // CUTIE PATPOTI
    CutieAmbience, CutieHeart, CutieGolden, CutieWrong, CutieMilestone, CutieVictory,
    // THE FINAL TREAT and the ending
    TreatPickup, TreatPlace, TreatWrong, TreatStamp, TreatVictory, FinalCinematic, CertificateStamp, Confetti,
    // Music
    MusicPortalWorld, MusicRich, MusicCutie, MusicFinalTreat, MusicEnding,
    // One dedicated clip per portal (in PortalId order), played while a hand hovers it.
    PortalClipRich, PortalClipCutie, PortalClipTreat, PortalClipSoWhat, PortalClipToxic, PortalClipGandD,
    PortalClipIndian, PortalClipLeh,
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
    float startAt = 0.0f;    // music only: playback (and loops) start here, in seconds
    bool resume = false;     // music only: coming back continues where it faded out
};

// The portal clip for portal index i (0..7, PortalId order).
Cue portalClip(int portal);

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
    // the cue is missing, on cooldown, or audio is unavailable. pitch > 1
    // plays it higher (and shorter), e.g. a different hover tone per portal.
    bool play(Cue c, float gain = 1.0f, float pitch = 1.0f);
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
    // Pause / resume the music where it is (sound effects keep playing).
    void pauseMusic(bool paused);
    // Jump the current music to a position (seconds from the file's start).
    void seekMusic(float seconds);
    // Where the current music is, in seconds from the file's start (-1 if none).
    float musicPosition() const { return musicSeconds_.load(); }

    // Exclusive channel (portal clips): starting a clip fades out the one
    // playing; it ducks the music like a voice line. Returns a token for the
    // queries below, or 0 if nothing could play.
    uint32_t playExclusive(Cue c, float fadeIn = 0.04f);
    void stopExclusive(float fadeSeconds = 0.12f);
    // Seconds the clip has actually played (0 until the mixer starts it).
    float exclusiveElapsed(uint32_t token) const;
    // True once the clip with this token has played to its end (not when stopped).
    bool exclusiveFinished(uint32_t token) const;
    // Whether sound can be heard at all (an output device opened).
    bool available() const { return available_.load(); }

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
        enum Type { Play, Loop, StopCue, Music, Dim, Unprotect, Exclusive, StopExclusive, Pause, Seek } type = Play;
        Cue cue = Cue::None;
        float gain = 1.0f, fade = 0.0f;
        bool protect = false;
        float pitch = 1.0f;      // Play; Seek: target seconds
        uint32_t token = 0;      // Exclusive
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
    std::atomic<uint32_t> nextToken_{0};
    std::atomic<uint32_t> exclusivePlaying_{0};   // token of the clip the mixer plays
    std::atomic<float> exclusiveSeconds_{0.0f};   // how far it has played
    std::atomic<float> musicSeconds_{-1.0f};      // position of the music that is fading in / playing
    std::atomic<uint32_t> exclusiveEnded_{0};     // token of the last clip that played to its end
    bool protectWaiting_ = false;      // protected song sent, not yet picked up by the mixer
    int protectSentStarts_ = 0;
    Cue musicTarget_ = Cue::None;
    Cue musicPending_ = Cue::None;
    float pendingFade_ = 1.5f;
    bool pendingQueued_ = false;
    bool resendMusic_ = false, resendProtect_ = false;   // asked for before the output opened
    float resendFade_ = 1.5f;
    std::atomic<bool> available_{false};

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Command> commands_;
    bool stopping_ = false;
    std::thread worker_;
    // Mixer-thread state.
    std::vector<std::unique_ptr<Voice>> voices_;
    std::array<double, size_t(Cue::Count)> resumeAt_{};   // resumable music: source frame it faded out at
    bool musicPaused_ = false;
    bool verbose_ = false;   // TWGW_AUDIO_VERBOSE: log every cue as it is played
    float duck_ = 1.0f, dim_ = 1.0f, dimTarget_ = 1.0f, dimRate_ = 2.0f;
};
