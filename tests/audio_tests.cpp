// AudioManager tests: missing files, loading and resampling, cooldowns,
// idempotent music, and the protected ending song. Needs no window; the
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
    writeWav(root / "some" / "1.wav", 0.4f, 48000, 2);               // old name for narrator_summon
    writeWav(root / "some" / "MUSIC_RICH.WAV", 2.0f, 44100, 2);      // upper case
    writeWav(root / "some" / "music_portal_world.wav", 2.0f, 44100, 2);
    writeWav(root / "some" / "music_ending.wav", 1.2f, 44100, 2);    // short "song" for the test
    { std::ofstream bad(root / "some" / "rich_coin.wav"); bad << "not a wav"; }
    AudioManager a;
    a.init((root / "some").string());
    check(a.has(Cue::Snap), "snap.wav loaded");
    check(std::abs(a.duration(Cue::Snap) - 0.5f) < 0.01f, "22.05 kHz mono resampled: duration kept (0.5 s)");
    check(a.has(Cue::NarratorSummon), "old name 1.wav is used for narrator_summon");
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
