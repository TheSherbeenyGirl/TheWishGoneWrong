// AudioManager tests: missing files, loading and resampling, cooldowns,
// idempotent music, the protected ending song, music offsets, streaming,
// the exclusive portal-clip channel, resume, pause and seek. Needs no window; the
// protection checks need an audio output and are skipped without one.
#include "audio.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;
static int failures = 0, checks = 0;
static void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) ++failures;
    std::cout << (ok ? "  ok    " : "  FAIL  ") << what << "\n";
}

// A quiet sine tone as a 16-bit PCM WAV.
static void writeWav(const fs::path& path, float seconds, int rate, int channels) {
    const uint32_t frames = uint32_t(seconds * float(rate));
    const uint32_t bytes = frames * uint32_t(channels) * 2u;
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4); u32(36 + bytes); f.write("WAVE", 4);
    f.write("fmt ", 4); u32(16); u16(1); u16(uint16_t(channels)); u32(uint32_t(rate));
    u32(uint32_t(rate * channels * 2)); u16(uint16_t(channels * 2)); u16(16);
    f.write("data", 4); u32(bytes);
    for (uint32_t i = 0; i < frames; ++i) {
        const int16_t v = int16_t(800.0 * std::sin(6.2831853 * 440.0 * i / rate));
        for (int c = 0; c < channels; ++c) u16(uint16_t(v));
    }
}

static void wait(AudioManager& a, float seconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<float>(seconds);
    while (std::chrono::steady_clock::now() < end) {
        a.update(0.02f);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

int main() {
    const fs::path root = fs::temp_directory_path() / ("twgw_audio_test_" + std::to_string(::getpid()));
    fs::create_directories(root / "empty");
    fs::create_directories(root / "some");

    std::cout << "Missing files never crash:\n";
    {
        AudioManager a;
        a.init((root / "empty").string());
        check(!a.has(Cue::Snap) && !a.has(Cue::MusicEnding), "nothing loaded from an empty folder");
        check(!a.play(Cue::Snap), "playing a missing sound returns false");
        a.setMusic(Cue::MusicRich);
        a.setMusic(Cue::MusicRich);
        a.update(0.016f);
        check(a.music() == Cue::MusicRich, "asking for missing music is remembered, silently");
        check(!a.musicProtected(), "no protection without the ending song");
        a.shutdown();
    }
    std::cout << "Loading, resampling, old names:\n";
    writeWav(root / "some" / "snap.wav", 0.5f, 22050, 1);            // mono 22.05 kHz
    writeWav(root / "some" / "swipeup.wav", 0.4f, 48000, 2);         // other accepted name for swipe_home
    writeWav(root / "some" / "MUSIC_RICH.WAV", 2.0f, 44100, 2);      // upper case
    writeWav(root / "some" / "music_portal_world.wav", 2.0f, 44100, 2);
    writeWav(root / "some" / "music_ending.wav", 1.2f, 44100, 2);    // short "song" for the test
    { std::ofstream bad(root / "some" / "rich_coin.wav"); bad << "not a wav"; }
    AudioManager a;
    a.init((root / "some").string());
    check(a.has(Cue::Snap), "snap.wav loaded");
    check(std::abs(a.duration(Cue::Snap) - 0.5f) < 0.01f, "22.05 kHz mono resampled: duration kept (0.5 s)");
    check(a.has(Cue::SwipeHome), "the other name swipeup.wav is used for swipe_home");
    check(a.has(Cue::MusicRich), "file names are case-insensitive");
    check(!a.has(Cue::RichCoin), "an unreadable file is reported and skipped");

    std::cout << "Cooldowns:\n";
    // play() returns false when there is no audio output; measure the cooldown only with one.
    wait(a, 0.2f);
    const bool first = a.play(Cue::Snap);
    const bool second = a.play(Cue::Snap);
    if (first) check(!second, "the same sound right away is suppressed (cooldown)");
    else std::cout << "  skip  no audio output: cooldown check skipped\n";

    std::cout << "Music:\n";
    for (int i = 0; i < 300; ++i) { a.setMusic(Cue::MusicPortalWorld); a.update(0.016f); }
    check(a.musicStarts(Cue::MusicPortalWorld) == 1, "asking for the same track 300 times starts it once");
    a.setMusic(Cue::MusicRich, 0.3f);
    check(a.music() == Cue::MusicRich && a.musicStarts(Cue::MusicRich) == 1, "switching tracks starts the new one once");
    a.setMusic(Cue::MusicPortalWorld, 0.3f);
    check(a.musicStarts(Cue::MusicPortalWorld) == 2, "coming back restarts the earlier track once");

    if (first) {
        std::cout << "Protected ending song:\n";
        a.setMusic(Cue::MusicEnding, 0.2f, true);
        wait(a, 0.15f);
        check(a.musicProtected(), "the ending song is protected while it plays");
        for (int i = 0; i < 50; ++i) a.setMusic(Cue::MusicPortalWorld);   // e.g. going back to the portals
        check(a.music() == Cue::MusicEnding, "a scene change does not cut the ending song");
        wait(a, 1.8f);
        check(!a.musicProtected(), "protection ends with the song");
        check(a.music() == Cue::MusicPortalWorld, "the waiting request plays after the song");
    } else {
        std::cout << "  skip  no audio output: protection checks skipped\n";
    }
    a.shutdown();

    std::cout << "Offsets, streaming and the portal-clip channel:\n";
    {
        fs::create_directories(root / "clips");
        writeWav(root / "clips" / "music_portal_world.wav", 16.0f, 44100, 2);   // long enough for a 10 s offset
        writeWav(root / "clips" / "music_rich.wav", 6.0f, 22050, 1);            // too short: plays from 0 s
        writeWav(root / "clips" / "richguy.wav", 0.6f, 44100, 2);               // portal clip for RICH RICH
        writeWav(root / "clips" / "soma.wav", 3.0f, 44100, 2);                  // portal clip for CUTIE PATPOTI
        writeWav(root / "clips" / "portal_hover.wav", 0.3f, 44100, 2);
        { std::ofstream m(root / "clips" / "shehata.m4a"); m << "not converted"; }   // reported, not ignored
        AudioManager c;
        c.init((root / "clips").string());
        check(std::abs(c.duration(Cue::MusicPortalWorld) - 16.0f) < 0.01f, "streamed WAV music reports its length");
        check(c.has(Cue::PortalClipRich) && c.has(Cue::PortalClipCutie), "portal clips found by their own names");
        check(!c.has(Cue::PortalClipLeh), "an unconverted .m4a is not loaded (and is reported)");
        check(portalClip(0) == Cue::PortalClipRich && portalClip(7) == Cue::PortalClipLeh && portalClip(8) == Cue::None,
              "portalClip() follows the portal order");
        check(cueInfo(Cue::MusicEnding).startAt == 10.0f && cueInfo(Cue::PortalClipRich).startAt == 0.0f,
              "music skips 10 s, portal clips start at 0 s");
        wait(c, 0.2f);
        if (c.available()) {
            const uint32_t t1 = c.playExclusive(Cue::PortalClipRich);
            wait(c, 0.25f);
            check(t1 != 0 && c.exclusiveElapsed(t1) > 0.05f && !c.exclusiveFinished(t1), "a portal clip plays and reports progress");
            wait(c, 0.7f);
            check(c.exclusiveFinished(t1), "a clip that plays to its end reports finished");
            const uint32_t t2 = c.playExclusive(Cue::PortalClipCutie);
            wait(c, 0.3f);
            c.stopExclusive(0.05f);
            wait(c, 3.0f);
            check(!c.exclusiveFinished(t2), "a stopped clip never reports finished (the hand left)");
            const uint32_t t3 = c.playExclusive(Cue::PortalClipCutie);
            wait(c, 0.2f);
            const uint32_t t4 = c.playExclusive(Cue::PortalClipRich);   // another portal: replaces it
            wait(c, 0.9f);
            check(!c.exclusiveFinished(t3) && c.exclusiveFinished(t4), "a new portal clip replaces the previous one");
            check(c.play(Cue::PortalHover, 1.0f, 1.5f), "a pitched one-shot plays");

            c.setMusic(Cue::MusicPortalWorld, 0.0f);
            wait(c, 0.5f);
            const float first = c.musicPosition();
            check(first >= 10.0f && first < 11.5f, "music starts at its 10 s offset (at " + std::to_string(first) + " s)");
            c.setMusic(Cue::MusicRich, 0.1f);   // too short for its offset: still plays, from 0 s
            wait(c, 0.4f);
            const float rich = c.musicPosition();
            check(rich >= 0.0f && rich < 1.0f, "a track too short for its offset plays from 0 s (at " + std::to_string(rich) + " s)");
            c.setMusic(Cue::MusicPortalWorld, 0.0f);   // resumes where it faded out
            wait(c, 0.2f);
            const float resumed = c.musicPosition();
            check(resumed > first, "the portal-world music resumes instead of restarting (at " + std::to_string(resumed) + " s)");
            c.pauseMusic(true);
            wait(c, 0.1f);
            const float pausedAt = c.musicPosition();
            wait(c, 0.4f);
            check(std::abs(c.musicPosition() - pausedAt) < 0.02f, "paused music holds its place");
            c.pauseMusic(false);
            c.seekMusic(12.0f);
            wait(c, 0.2f);
            const float sought = c.musicPosition();
            check(sought >= 12.0f && sought < 12.5f, "seeking moves the music (to " + std::to_string(sought) + " s)");
            check(c.musicStarts(Cue::MusicPortalWorld) == 2 && c.musicStarts(Cue::MusicRich) == 1,
                  "music, pause, seek and resume run without restarting anything twice");
        } else {
            check(c.playExclusive(Cue::PortalClipRich) == 0, "without audio output a portal clip returns no token");
            std::cout << "  skip  no audio output: playback checks skipped\n";
        }
        c.shutdown();
    }

    std::cout << "Manifest:\n";
    const fs::path manifest = root / "AUDIO_MANIFEST.md";
    check(writeAudioManifest(manifest.string()), "manifest written");
    std::ifstream in(manifest);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    bool all = true;
    for (const CueInfo& c : cueTable()) all = all && text.find(std::string("`") + c.name + ".") != std::string::npos;
    check(all, "every cue's file name is in the manifest");

    fs::remove_all(root);
    std::cout << (failures ? "FAILED " : "PASSED ") << (checks - failures) << "/" << checks << "\n";
    return failures ? 1 : 0;
}
