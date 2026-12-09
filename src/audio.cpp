#include "audio.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

// stb_vorbis implementation lives in this translation unit only (its macros
// would clash elsewhere). Decodes .ogg sound effects and streams .ogg music.
#include <stb/stb_vorbis.h>

namespace {
constexpr int RATE = 44100;
constexpr const char* SFX = "Sound effect";
constexpr const char* MUS = "Music";
constexpr const char* VOX = "Voice clip";

// clang-format off
// THE cue table. The manifest (AUDIO_MANIFEST.md) is generated from it.
const std::vector<CueInfo> TABLE = {
  // ---- Main flow -------------------------------------------------------------------------------
  {Cue::Snap, "snap", Bus::Sfx, false, false, 0.6f, 0.9f, "", "1. Main flow",
   "A crisp magical finger-snap accent: a click with a short sparkle tail.",
   "The player's snap is recognised on the opening screen.", "0.3-0.8 s"},
  {Cue::SmokeAppear, "smoke_appear", Bus::Sfx, false, true, 2.0f, 0.85f, "", "1. Main flow",
   "A soft 'poof' that swells into a swirling airy whoosh of smoke.",
   "Right after the snap, as the smoke bursts out.", "1.5-2.5 s"},
  {Cue::LampMaterialize, "lamp_materialize", Bus::Sfx, false, true, 2.0f, 0.8f, "", "1. Main flow",
   "A rising crystalline shimmer, like gold forming out of thin air.",
   "As the lamp dissolves into view inside the smoke.", "1.5-2.5 s"},
  {Cue::LampTouch, "lamp_touch", Bus::Sfx, false, false, 1.2f, 0.7f, "", "1. Main flow",
   "A soft warm chime / metallic hum that starts when a hand touches the lamp.",
   "When the player's hand first touches the lamp (lamp becomes selectable / responds).", "0.5-1.0 s"},
  {Cue::LampShake, "lamp_shake", Bus::Sfx, false, false, 2.0f, 0.75f, "", "1. Main flow",
   "Brass rattling and trembling, as if something inside the lamp is waking.",
   "When the lamp starts to tremble during the awakening.", "1.0-1.8 s"},
  {Cue::LampAwaken, "lamp_awaken", Bus::Sfx, false, true, 3.0f, 0.95f, "", "1. Main flow",
   "A big magical swell ending in a bright golden 'boom' / energy pulse.",
   "The golden energy pulse at the peak of the awakening.", "2.0-3.0 s"},
  {Cue::PortalsEmerge, "portals_emerge", Bus::Sfx, false, true, 3.0f, 0.8f, "", "1. Main flow",
   "Several magical whooshes rising and spreading out, ending in a shimmer.",
   "When the portals fly out of the lamp.", "1.5-2.5 s"},
  {Cue::LampHum, "lamp_hum", Bus::Sfx, true, false, 0.0f, 0.22f, "", "1. Main flow",
   "A low, warm magical hum with a slow shimmer. Must loop seamlessly; very quiet.",
   "Loops softly while the lamp is visible (from its reveal until a portal is entered).", "4-10 s (loop)"},
  {Cue::LampRub, "lamp_rub", Bus::Sfx, true, false, 0.0f, 0.5f, "", "1. Main flow",
   "Soft brass being rubbed: a gentle airy friction with a rising warm tone. Must loop.",
   "Loops while a hand rests on / rubs the lamp to wake it; stops when the hand leaves.", "1-3 s (loop)"},
  // ---- Portals and transitions -----------------------------------------------------------------
  {Cue::PortalHover, "portal_hover", Bus::Sfx, false, true, 0.15f, 0.45f, "", "2. Portals and transitions",
   "A short soft magical hum / chime: the portal notices your hand (played at a different pitch per portal).",
   "A hand moves onto any portal.", "0.3-0.7 s"},
  {Cue::PortalSelect, "portal_select", Bus::Sfx, false, true, 1.0f, 0.9f, "", "2. Portals and transitions",
   "A confident confirmation chime with a rising sparkle.",
   "The hand has rested long enough: the portal is chosen.", "0.6-1.2 s"},
  {Cue::PortalLocked, "portal_locked", Bus::Sfx, false, true, 1.5f, 0.7f, "", "2. Portals and transitions",
   "A low 'denied' thunk with a rattle of chains.",
   "A hand touches THE FINAL TREAT while it is still locked.", "0.4-0.9 s"},
  {Cue::PortalComingSoon, "portal_coming_soon", Bus::Sfx, false, true, 1.5f, 0.6f, "", "2. Portals and transitions",
   "A muted, slightly playful shimmer that fades out ('not yet').",
   "A hand touches one of the COMING SOON portals.", "0.4-0.9 s"},
  {Cue::PortalUnlock, "portal_unlock", Bus::Sfx, false, true, 3.0f, 1.0f, "", "2. Portals and transitions",
   "Chains breaking and a lock bursting open into a triumphant magical chord.",
   "THE FINAL TREAT unlocks after both first games are completed.", "2.0-3.5 s"},
  {Cue::TransitionWhoosh, "transition_whoosh", Bus::Sfx, false, true, 1.0f, 0.85f, "", "2. Portals and transitions",
   "A cinematic whoosh / riser: the camera pulls into the story.",
   "The cinematic intro begins after a portal is chosen.", "1.0-1.8 s"},
  {Cue::PortalEnter, "portal_enter", Bus::Sfx, false, true, 1.0f, 0.9f, "", "2. Portals and transitions",
   "A swirling vortex rush that ends with a soft 'pop' into a new world.",
   "The portal opens and swallows the view; the mini-game starts.", "1.0-1.6 s"},
  {Cue::SwipeHome, "swipe_home", Bus::Sfx, false, true, 0.8f, 0.8f, "swipeup", "2. Portals and transitions",
   "A quick upward swish.", "The swipe-up gesture is recognised in a game.", "0.3-0.7 s"},
  {Cue::GameExit, "game_exit", Bus::Sfx, false, true, 1.0f, 0.8f, "", "2. Portals and transitions",
   "A rising airy transition, like being lifted out of the scene.",
   "The rising veil that leaves a mini-game.", "0.8-1.3 s"},
  {Cue::ReturnPortals, "return_portals", Bus::Sfx, false, true, 1.0f, 0.7f, "", "2. Portals and transitions",
   "A gentle magical shimmer: back in the portal world.", "The portal world is revealed again after a game.",
   "0.8-1.5 s"},
  {Cue::GameComplete, "game_complete", Bus::Sfx, false, true, 2.0f, 0.85f, "", "2. Portals and transitions",
   "A satisfying 'stamp + chime': a wish ticked off.",
   "Back at the portals after finishing a game, as its portal is marked COMPLETED.", "1.0-2.0 s"},
  {Cue::UiHover, "ui_hover", Bus::Sfx, false, false, 0.4f, 0.5f, "", "2. Portals and transitions",
   "A tiny soft tick.", "A hand starts resting on a START / AGAIN / ending button.", "0.1-0.3 s"},
  {Cue::UiConfirm, "ui_confirm", Bus::Sfx, false, true, 0.5f, 0.8f, "", "2. Portals and transitions",
   "A clean confirmation click/chime.", "A button's dwell completes (START, AGAIN, PORTALS, RESTART).", "0.3-0.6 s"},
  {Cue::UiInvalid, "ui_invalid", Bus::Sfx, false, false, 1.0f, 0.6f, "", "2. Portals and transitions",
   "A soft, friendly 'nope' buzz.",
   "A gesture that cannot be done right now (e.g. swiping up while pulling money).", "0.3-0.6 s"},
  // ---- RICH RICH ----------------------------------------------------------------------
  {Cue::RichServe, "rich_serve", Bus::Sfx, false, true, 0.4f, 0.75f, "", "3. RICH RICH",
   "A cash-register 'ka-ching' / drawer opening.", "The cashier serves the next coin or note.", "0.5-1.0 s"},
  {Cue::RichCoin, "rich_coin", Bus::Sfx, false, true, 0.1f, 0.85f, "", "3. RICH RICH",
   "Coins clinking into a treasure chest.", "A coin goes into the treasure chest (correct).", "0.3-0.8 s"},
  {Cue::RichCash, "rich_cash", Bus::Sfx, false, true, 0.1f, 0.85f, "", "3. RICH RICH",
   "Paper money rustle + a small cash 'cha-ching'.", "A note goes into the wallet (correct).", "0.4-0.9 s"},
  {Cue::RichWrong, "rich_wrong", Bus::Sfx, false, true, 0.6f, 0.75f, "", "3. RICH RICH",
   "A comic 'bonk' / short buzzer.", "Money hits the wrong place and bounces back.", "0.3-0.7 s"},
  {Cue::RichHalfway, "rich_halfway", Bus::Sfx, false, false, 2.0f, 0.7f, "", "3. RICH RICH",
   "A short rising 'cash' arpeggio: progress!", "Half of the money has been deposited.", "0.6-1.2 s"},
  {Cue::RichVictory, "rich_victory", Bus::Sfx, false, true, 3.0f, 1.0f, "", "3. RICH RICH",
   "A flashy, comic 'big money' fanfare with coins raining.", "All money deposited: Rich Rich is complete.",
   "2.5-5.0 s"},
  // ---- CUTIE PATPOTI ----------------------------------------------------------------------------
  {Cue::CutieAmbience, "cutie_ambience", Bus::Sfx, true, false, 0.0f, 0.35f, "", "4. CUTIE PATPOTI",
   "Soft romantic ambience: airy pads, gentle wind chimes, distant sparkles. Must loop seamlessly.",
   "Loops quietly under the music during CUTIE PATPOTI.", "20-60 s (loop)"},
  {Cue::CutieHeart, "cutie_heart", Bus::Sfx, false, true, 0.08f, 0.8f, "", "4. CUTIE PATPOTI",
   "A soft bubbly 'pop' with a sweet sparkle.", "A pink heart is caught.", "0.3-0.6 s"},
  {Cue::CutieGolden, "cutie_golden", Bus::Sfx, false, false, 0.2f, 0.85f, "", "4. CUTIE PATPOTI",
   "A brighter, magical version of the heart pop (harp gliss).", "A rare golden heart is caught.", "0.6-1.0 s"},
  {Cue::CutieWrong, "cutie_wrong", Bus::Sfx, false, true, 0.5f, 0.75f, "", "4. CUTIE PATPOTI",
   "A small glassy crack with a sad 'aww' tone.", "A broken heart is touched.", "0.4-0.8 s"},
  {Cue::CutieMilestone, "cutie_milestone", Bus::Sfx, false, false, 1.0f, 0.7f, "", "4. CUTIE PATPOTI",
   "A warm little harp phrase.", "The love meter passes a quarter mark.", "0.6-1.2 s"},
  {Cue::CutieVictory, "cutie_victory", Bus::Sfx, false, true, 3.0f, 1.0f, "", "4. CUTIE PATPOTI",
   "A romantic, sweet victory phrase (strings / harp, a little comic).", "The love meter is full.", "3.0-5.0 s"},
  // ---- THE FINAL TREAT and the ending -----------------------------------------------------------
  {Cue::TreatPickup, "treat_pickup", Bus::Sfx, false, true, 0.15f, 0.65f, "", "5. THE FINAL TREAT and ending",
   "A light magical pluck, like lifting a glowing letter.", "A seal (rune) is picked up with a pinch.", "0.2-0.4 s"},
  {Cue::TreatPlace, "treat_place", Bus::Sfx, false, true, 0.1f, 0.85f, "", "5. THE FINAL TREAT and ending",
   "A pen-scratch + bright chime: written onto the certificate.", "A seal is placed in its correct slot.",
   "0.4-0.8 s"},
  {Cue::TreatWrong, "treat_wrong", Bus::Sfx, false, true, 0.5f, 0.7f, "", "5. THE FINAL TREAT and ending",
   "A soft paper 'fwip' with a low dissonant tone.", "A seal is placed in the wrong slot and bounces off.",
   "0.4-0.8 s"},
  {Cue::TreatStamp, "treat_stamp", Bus::Sfx, false, true, 1.0f, 0.95f, "", "5. THE FINAL TREAT and ending",
   "A heavy official rubber-stamp thud followed by a magical shimmer.",
   "One part of Mared's certificate is completed (end of each round).", "0.8-1.5 s"},
  {Cue::TreatVictory, "treat_victory", Bus::Sfx, false, true, 3.0f, 1.0f, "", "5. THE FINAL TREAT and ending",
   "An emotional, warm resolving chord.", "The whole certificate is completed.", "2.5-4.0 s"},
  {Cue::FinalCinematic, "final_cinematic", Bus::Sfx, false, true, 5.0f, 1.0f, "", "5. THE FINAL TREAT and ending",
   "A deep cinematic boom / riser that opens the finale.", "The final cinematic begins.", "2.0-4.0 s"},
  {Cue::CertificateStamp, "certificate_stamp", Bus::Sfx, false, true, 2.0f, 1.0f, "", "5. THE FINAL TREAT and ending",
   "A big satisfying stamp 'THUNK' on paper with a sparkle.", "The final seal lands on the certificate in the ending.",
   "0.6-1.2 s"},
  {Cue::Confetti, "confetti", Bus::Sfx, false, false, 2.0f, 0.6f, "", "5. THE FINAL TREAT and ending",
   "A soft celebratory flutter of paper confetti with a gentle sparkle.",
   "Right after the certificate stamp, as the gold confetti starts to fall.", "1.5-3.0 s"},
  // ---- Music --------------------------------------------------------------------------------------
  {Cue::MusicPortalWorld, "music_portal_world", Bus::Music, true, true, 0.0f, 0.55f, "main_theme,Background_no_lyrics",
   "6. Music",
   "Main theme for the portal world: magical, a little comic, oriental colour. Loops seamlessly.",
   "From the awakened lamp through the portal world (fades under cinematics); resumes where it left off.",
   "1-3 min (loop)", 10.0f, true},
  {Cue::MusicRich, "music_rich", Bus::Music, true, true, 0.0f, 0.45f, "rich_music,Background_no_lyrics", "6. Music",
   "Flashy, comic 'money' groove. Leave room for the coin sounds.", "During RICH RICH.",
   "1-3 min (loop)", 10.0f},
  {Cue::MusicCutie, "music_cutie", Bus::Music, true, true, 0.0f, 0.45f, "cutie_music,Background_no_lyrics", "6. Music",
   "Dreamy romantic theme.", "During CUTIE PATPOTI.", "1-3 min (loop)", 10.0f},
  {Cue::MusicFinalTreat, "music_final_treat", Bus::Music, true, true, 0.0f, 0.45f,
   "final_treat_music,Background_no_lyrics", "6. Music",
   "Warm, emotional, building theme: the journey's conclusion.", "During THE FINAL TREAT.", "1-3 min (loop)", 10.0f},
  {Cue::MusicEnding, "music_ending", Bus::Music, false, true, 0.0f, 0.75f, "final_ending_song,background_with_lyrics",
   "6. Music",
   "The film's ending song with vocals (your file). Plays once and is never cut by scene changes.",
   "Mared receives his certificate: the final cinematic after THE FINAL TREAT.", "full song", 10.0f},
  // ---- Portal clips ------------------------------------------------------------------------------
  {Cue::PortalClipRich, "richguy", Bus::Voice, false, true, 0.0f, 0.85f, "portal_rich_rich", "7. Portal clips",
   "Film clip for RICH RICH.", "A hand hovers RICH RICH; when it finishes, the wish opens.", "5-30 s"},
  {Cue::PortalClipCutie, "soma", Bus::Voice, false, true, 0.0f, 0.85f, "portal_cutie_patpoti", "7. Portal clips",
   "Film clip for CUTIE PATPOTI.", "A hand hovers CUTIE PATPOTI; when it finishes, the wish opens.", "5-30 s"},
  {Cue::PortalClipTreat, "final treat", Bus::Voice, false, true, 0.0f, 1.0f, "portal_final_treat", "7. Portal clips",
   "Film clip for THE FINAL TREAT.",
   "A hand hovers THE FINAL TREAT (locked: plays while hovered; unlocked: the wish opens when it finishes).", "5-40 s"},
  {Cue::PortalClipSoWhat, "captain_misho", Bus::Voice, false, true, 0.0f, 0.8f, "portal_so_what", "7. Portal clips",
   "Film clip for SO WHAT? (gym).", "A hand hovers SO WHAT? (coming soon: plays while hovered).", "5-30 s"},
  {Cue::PortalClipToxic, "Elkbeer_awy", Bus::Voice, false, true, 0.0f, 0.85f, "portal_toxic_masculinity",
   "7. Portal clips", "Film clip for TOXIC MASCULINITY.",
   "A hand hovers TOXIC MASCULINITY (coming soon: plays while hovered).", "5-30 s"},
  {Cue::PortalClipGandD, "h_dabour", Bus::Voice, false, true, 0.0f, 0.85f, "portal_g_and_d", "7. Portal clips",
   "Film clip for G&D.", "A hand hovers G&D (coming soon: plays while hovered).", "5-30 s"},
  {Cue::PortalClipIndian, "indianguy", Bus::Voice, false, true, 0.0f, 0.9f, "portal_indian_broder", "7. Portal clips",
   "Film clip for INDIAN BRODER.", "A hand hovers INDIAN BRODER (coming soon: plays while hovered).", "5-30 s"},
  {Cue::PortalClipLeh, "shehata", Bus::Voice, false, true, 0.0f, 0.8f, "portal_leh", "7. Portal clips",
   "Film clip for LEH? (Hasan Shehata).", "A hand hovers LEH? (coming soon: plays while hovered).", "5-30 s"},
};
// clang-format on

uint16_t u16(const std::vector<uint8_t>& b, size_t i) { return uint16_t(b[i]) | (uint16_t(b[i + 1]) << 8); }
uint32_t u32(const std::vector<uint8_t>& b, size_t i) {
    return uint32_t(b[i]) | (uint32_t(b[i + 1]) << 8) | (uint32_t(b[i + 2]) << 16) | (uint32_t(b[i + 3]) << 24);
}

// Resamples interleaved float frames (1 or 2 channels) to 44.1 kHz stereo int16.
std::vector<int16_t> toStereo44(const std::function<float(size_t, int)>& sample, size_t srcFrames, int channels,
                                int rate) {
    std::vector<int16_t> out;
    if (srcFrames == 0) return out;
    const size_t dst = std::max<size_t>(1, size_t(std::llround(double(srcFrames) * RATE / double(rate))));
    out.resize(dst * 2);
    for (size_t i = 0; i < dst; ++i) {
        const double src = double(i) * double(rate) / RATE;
        const size_t lo = std::min<size_t>(size_t(src), srcFrames - 1), hi = std::min(lo + 1, srcFrames - 1);
        const float m = float(src - double(lo));
        for (int ch = 0; ch < 2; ++ch) {
            const int c = channels == 1 ? 0 : ch;
            const float v = sample(lo, c) * (1.0f - m) + sample(hi, c) * m;
            out[i * 2 + ch] = int16_t(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
        }
    }
    return out;
}

bool loadWav(const std::string& path, std::vector<int16_t>& out, std::string& why) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) { why = "cannot open"; return false; }
    const auto length = file.tellg();
    if (length < 44) { why = "file too short"; return false; }
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(bytes.data()), length);
    if (!file || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        why = "not a RIFF/WAVE file";
        return false;
    }
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    size_t dataOffset = 0, dataSize = 0;
    for (size_t at = 12; at + 8 <= bytes.size();) {
        const uint32_t chunk = u32(bytes, at + 4);
        const size_t body = at + 8;
        if (body + chunk > bytes.size()) { if (dataOffset == 0 && std::memcmp(bytes.data() + at, "data", 4) == 0) { dataOffset = body; dataSize = bytes.size() - body; } break; }
        if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0 && chunk >= 16) {
            format = u16(bytes, body); channels = u16(bytes, body + 2); rate = u32(bytes, body + 4); bits = u16(bytes, body + 14);
            if (format == 0xFFFE && chunk >= 26) format = u16(bytes, body + 24);   // WAVE_FORMAT_EXTENSIBLE
        } else if (std::memcmp(bytes.data() + at, "data", 4) == 0) { dataOffset = body; dataSize = chunk; }
        at = body + chunk + (chunk & 1u);
    }
    if ((format != 1 && format != 3) || channels < 1 || channels > 2 || rate < 8000 || rate > 192000 || !dataSize) {
        why = "unsupported WAV (use PCM 8/16/24/32-bit or float, mono or stereo)";
        return false;
    }
    if (!((format == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32))) {
        why = "unsupported WAV sample format";
        return false;
    }
    const size_t bps = bits / 8, frameBytes = bps * channels;
    const size_t frames = dataSize / frameBytes;
    auto sample = [&](size_t frame, int ch) -> float {
        const size_t o = dataOffset + frame * frameBytes + size_t(ch) * bps;
        if (format == 3) { float v = 0; std::memcpy(&v, bytes.data() + o, 4); return v; }
        if (bits == 8) return (float(bytes[o]) - 128.0f) / 128.0f;
        if (bits == 16) return float(int16_t(u16(bytes, o))) / 32768.0f;
        if (bits == 24) {
            int32_t v = int32_t(bytes[o]) | (int32_t(bytes[o + 1]) << 8) | (int32_t(bytes[o + 2]) << 16);
            if (v & 0x800000) v |= ~0xffffff;
            return float(v) / 8388608.0f;
        }
        return float(double(int32_t(u32(bytes, o))) / 2147483648.0);
    };
    out = toStereo44(sample, frames, channels, int(rate));
    return !out.empty();
}

bool loadOgg(const std::string& path, std::vector<int16_t>& out, std::string& why) {
    int channels = 0, rate = 0;
    short* data = nullptr;
    const int frames = stb_vorbis_decode_filename(path.c_str(), &channels, &rate, &data);
    if (frames <= 0 || !data) { why = "cannot decode Ogg Vorbis"; return false; }
    auto sample = [&](size_t f, int ch) { return float(data[f * size_t(channels) + size_t(ch)]) / 32768.0f; };
    out = toStereo44(sample, size_t(frames), std::min(channels, 2), rate);
    std::free(data);
    return !out.empty();
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}
std::vector<std::string> splitAliases(const char* s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) if (!item.empty()) out.push_back(item);
    return out;
}
}  // namespace

const std::vector<CueInfo>& cueTable() { return TABLE; }
const CueInfo& cueInfo(Cue c) {
    for (const CueInfo& i : TABLE) if (i.cue == c) return i;
    return TABLE.front();
}

// ------------------------------------------------------------------ clips ---
namespace {
// Header of a PCM / float WAV, read without loading the samples (for streaming).
struct WavInfo {
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    size_t dataOffset = 0, frames = 0;
};
bool readWavHeader(const std::string& path, WavInfo& w, std::string& why) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { why = "cannot open"; return false; }
    f.seekg(0, std::ios::end);
    const size_t fileSize = size_t(f.tellg());
    f.seekg(0);
    char riff[12];
    if (!f.read(riff, 12) || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        why = "not a RIFF/WAVE file";
        return false;
    }
    size_t dataSize = 0;
    size_t at = 12;
    while (at + 8 <= fileSize) {
        uint8_t head[8];
        f.seekg(std::streamoff(at));
        if (!f.read(reinterpret_cast<char*>(head), 8)) break;
        const uint32_t chunk = uint32_t(head[4]) | (uint32_t(head[5]) << 8) | (uint32_t(head[6]) << 16) | (uint32_t(head[7]) << 24);
        const size_t body = at + 8;
        if (std::memcmp(head, "fmt ", 4) == 0 && chunk >= 16) {
            std::vector<uint8_t> b(std::min<uint32_t>(chunk, 64));
            f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
            w.format = u16(b, 0); w.channels = u16(b, 2); w.rate = u32(b, 4); w.bits = u16(b, 14);
            if (w.format == 0xFFFE && b.size() >= 26) w.format = u16(b, 24);   // WAVE_FORMAT_EXTENSIBLE
        } else if (std::memcmp(head, "data", 4) == 0) {
            w.dataOffset = body;
            dataSize = std::min<size_t>(chunk, fileSize - body);   // tolerate a truncated data chunk
            break;
        }
        at = body + chunk + (chunk & 1u);
    }
    if ((w.format != 1 && w.format != 3) || w.channels < 1 || w.channels > 2 || w.rate < 8000 || w.rate > 192000 ||
        !dataSize) {
        why = "unsupported WAV (use PCM 8/16/24/32-bit or float, mono or stereo)";
        return false;
    }
    if (!((w.format == 1 && (w.bits == 8 || w.bits == 16 || w.bits == 24 || w.bits == 32)) ||
          (w.format == 3 && w.bits == 32))) {
        why = "unsupported WAV sample format";
        return false;
    }
    w.frames = dataSize / (size_t(w.bits / 8) * w.channels);
    return w.frames > 0;
}
// Music shorter than its offset plus this keeps playing from the start.
constexpr float MIN_SECONDS_AFTER_OFFSET = 5.0f;
// Anything longer than this is streamed from disk instead of decoded into memory.
constexpr float STREAM_LONGER_THAN = 12.0f;
constexpr size_t MAX_VOICES = 48;
}  // namespace

struct AudioManager::Clip {
    enum class Source { Memory, Vorbis, Wav };
    std::string path;
    Source source = Source::Memory;
    std::vector<int16_t> pcm;    // Memory: stereo 44.1 kHz
    WavInfo wav;                 // Wav: header of the streamed file
    int srcRate = RATE;          // sample rate of the frames counted below
    size_t srcFrames = 0;        // length in source frames
    size_t startFrame = 0;       // music offset (and loop point), in source frames
    float seconds = 0.0f;
    bool streamed() const { return source != Source::Memory; }
};

struct AudioManager::Voice {
    Cue cue = Cue::None;
    Bus bus = Bus::Sfx;
    std::shared_ptr<Clip> clip;
    double pos = 0.0;            // Memory: position in frames (fractional when pitched)
    double rate = 1.0;           // source frames per output frame
    // Streaming state: sbuf holds decoded stereo frames, the first one is source frame `base`.
    stb_vorbis* vorbis = nullptr;
    std::ifstream wavFile;
    size_t wavCursor = 0;
    std::vector<uint8_t> raw;
    std::vector<short> sbuf;
    size_t sframes = 0;
    double spos = 0.0, base = 0.0;
    float gain = 1.0f, target = 1.0f, step = 1.0f;   // step: gain change per output frame
    bool loop = false, stopAtZero = false, done = false, ended = false, isProtected = false, exclusive = false;
    uint32_t token = 0;
    ~Voice() { if (vorbis) stb_vorbis_close(vorbis); }

    bool open() {
        if (!clip->streamed()) return true;
        sbuf.resize(4096 * 2);
        if (clip->source == Clip::Source::Vorbis) {
            int err = 0;
            vorbis = stb_vorbis_open_filename(clip->path.c_str(), &err, nullptr);
            return vorbis != nullptr;
        }
        wavFile.open(clip->path, std::ios::binary);
        return bool(wavFile);
    }
    // Decodes up to cap stereo frames from the stream; returns how many.
    int pull(short* dst, size_t cap) {
        if (clip->source == Clip::Source::Vorbis)
            return stb_vorbis_get_samples_short_interleaved(vorbis, 2, dst, int(cap * 2));
        const WavInfo& w = clip->wav;
        const size_t left = w.frames > wavCursor ? w.frames - wavCursor : 0;
        const size_t n = std::min(cap, left);
        if (n == 0) return 0;
        const size_t bps = w.bits / 8, fb = bps * w.channels;
        raw.resize(n * fb);
        wavFile.read(reinterpret_cast<char*>(raw.data()), std::streamsize(raw.size()));
        const size_t got = size_t(wavFile.gcount()) / fb;
        for (size_t i = 0; i < got; ++i)
            for (int ch = 0; ch < 2; ++ch) {
                const size_t o = i * fb + size_t(w.channels == 1 ? 0 : ch) * bps;
                float v;
                if (w.format == 3) std::memcpy(&v, raw.data() + o, 4);
                else if (w.bits == 8) v = (float(raw[o]) - 128.0f) / 128.0f;
                else if (w.bits == 16) v = float(int16_t(u16(raw, o))) / 32768.0f;
                else if (w.bits == 24) {
                    int32_t s = int32_t(raw[o]) | (int32_t(raw[o + 1]) << 8) | (int32_t(raw[o + 2]) << 16);
                    if (s & 0x800000) s |= ~0xffffff;
                    v = float(s) / 8388608.0f;
                } else v = float(double(int32_t(u32(raw, o))) / 2147483648.0);
                dst[i * 2 + ch] = short(std::clamp(v, -1.0f, 1.0f) * 32767.0f);
            }
        wavCursor += got;
        return int(got);
    }
    // Moves playback to a source frame (clamped to the clip).
    void seek(size_t frame) {
        frame = std::min(frame, clip->srcFrames > 0 ? clip->srcFrames - 1 : 0);
        if (!clip->streamed()) { pos = double(frame); return; }
        if (clip->source == Clip::Source::Vorbis) {
            if (!stb_vorbis_seek(vorbis, unsigned(frame))) { stb_vorbis_seek_start(vorbis); frame = 0; }
        } else {
            wavFile.clear();
            wavFile.seekg(std::streamoff(clip->wav.dataOffset + frame * (clip->wav.bits / 8) * clip->wav.channels));
            wavCursor = frame;
        }
        sframes = 0;
        spos = 0.0;
        base = double(frame);
    }
    double position() const { return clip->streamed() ? base + spos : pos; }
    float elapsedSeconds() const {
        return float((position() - double(clip->startFrame)) / double(std::max(1, clip->srcRate)));
    }
    // One stereo frame; false when the voice has ended.
    bool next(float& l, float& r) {
        if (!clip->streamed()) {
            const size_t n = clip->pcm.size() / 2;
            if (n == 0) return false;
            if (pos >= double(n)) {
                if (!loop) return false;
                pos = double(std::min(clip->startFrame, n - 1));
            }
            const size_t i = size_t(pos), j = std::min(i + 1, n - 1);
            const float m = float(pos - double(i));
            l = (clip->pcm[i * 2] * (1.0f - m) + clip->pcm[j * 2] * m) / 32768.0f;
            r = (clip->pcm[i * 2 + 1] * (1.0f - m) + clip->pcm[j * 2 + 1] * m) / 32768.0f;
            pos += rate;
            return true;
        }
        int guard = 0;
        while (spos + 1.0 >= double(sframes)) {
            if (sframes > 0) {   // keep the last frame for interpolation
                sbuf[0] = sbuf[(sframes - 1) * 2];
                sbuf[1] = sbuf[(sframes - 1) * 2 + 1];
                spos -= double(sframes - 1);
                base += double(sframes - 1);
                sframes = 1;
            }
            const int got = pull(sbuf.data() + sframes * 2, sbuf.size() / 2 - sframes);
            if (got <= 0) {
                if (!loop || ++guard > 1) return false;
                seek(clip->startFrame);   // loops return to the offset
                continue;
            }
            sframes += size_t(got);
        }
        const size_t i = size_t(spos);
        const float m = float(spos - double(i));
        l = (sbuf[i * 2] * (1.0f - m) + sbuf[i * 2 + 2] * m) / 32768.0f;
        r = (sbuf[i * 2 + 1] * (1.0f - m) + sbuf[i * 2 + 3] * m) / 32768.0f;
        spos += rate;
        return true;
    }
};

Cue portalClip(int portal) {
    static const Cue clips[] = {Cue::PortalClipRich,  Cue::PortalClipCutie, Cue::PortalClipTreat,
                                Cue::PortalClipSoWhat, Cue::PortalClipToxic, Cue::PortalClipGandD,
                                Cue::PortalClipIndian, Cue::PortalClipLeh};
    return portal >= 0 && portal < 8 ? clips[portal] : Cue::None;
}

AudioManager::AudioManager() {
    for (auto& v : busVolume_) v.store(1.0f);
    clips_.resize(size_t(Cue::Count));
}
AudioManager::~AudioManager() { shutdown(); }

void AudioManager::init(const std::string& dir) {
    if (const char* env = std::getenv("TWGW_AUDIO_DIR")) dir_ = env;
    else dir_ = dir.empty() ? "assets/audio" : dir;
    auto envVolume = [](const char* name, float fallback) {
        const char* v = std::getenv(name);
        return v ? std::clamp(std::strtof(v, nullptr), 0.0f, 1.0f) : fallback;
    };
    busVolume_[size_t(Bus::Music)].store(envVolume("TWGW_MUSIC_VOLUME", 0.8f));
    busVolume_[size_t(Bus::Sfx)].store(envVolume("TWGW_SFX_VOLUME", 1.0f));
    busVolume_[size_t(Bus::Voice)].store(envVolume("TWGW_VOICE_VOLUME", 1.0f));

    // Index the folder once (case-insensitive file names).
    std::map<std::string, std::string> files;   // lower-case name -> real path
    std::error_code ec;
    if (std::filesystem::is_directory(dir_, ec))
        for (const auto& e : std::filesystem::directory_iterator(dir_, ec))
            if (e.is_regular_file(ec)) files[lower(e.path().filename().string())] = e.path().string();
    auto isUnconvertible = [](const std::string& ext) {
        return ext == ".mp3" || ext == ".m4a" || ext == ".flac" || ext == ".aac";
    };
    std::set<std::string> used;
    std::vector<const CueInfo*> missingEssential, missingOptional;
    int loaded = 0;
    for (const CueInfo& info : TABLE) {
        std::vector<std::string> names{info.name};
        for (const auto& a : splitAliases(info.aliases)) names.push_back(a);
        std::string found, unconverted;
        for (const auto& n : names) {
            for (const char* ext : {".ogg", ".wav"}) {
                auto it = files.find(lower(n + ext));
                if (it != files.end()) { found = it->second; used.insert(it->first); break; }
            }
            if (!found.empty()) break;
            for (const char* ext : {".m4a", ".mp3", ".flac", ".aac"})
                if (unconverted.empty() && files.count(lower(n + ext))) unconverted = files[lower(n + ext)];
        }
        if (found.empty()) {
            if (!unconverted.empty())
                std::cerr << "[audio] " << info.name << ": found " << unconverted
                          << " but M4A/MP3/FLAC cannot be decoded directly; run tools/convert_audio.sh "
                             "(or rebuild) to create the .ogg next to it. This cue stays silent.\n";
            (info.essential ? missingEssential : missingOptional).push_back(&info);
            continue;
        }
        auto clip = std::make_shared<Clip>();
        clip->path = found;
        std::string why;
        const bool ogg = lower(std::filesystem::path(found).extension().string()) == ".ogg";
        bool ok = false;
        // Probe the length first: music and long clips are streamed, the rest decoded once.
        float probed = 0.0f;
        WavInfo wav;
        stb_vorbis* probe = nullptr;
        if (ogg) {
            int err = 0;
            probe = stb_vorbis_open_filename(found.c_str(), &err, nullptr);
            if (probe) probed = stb_vorbis_stream_length_in_seconds(probe);
            else why = "cannot open Ogg Vorbis (error " + std::to_string(err) + ")";
        } else if (readWavHeader(found, wav, why)) {
            probed = float(double(wav.frames) / wav.rate);
        }
        if (probe || wav.frames) {
            if (info.bus == Bus::Music || probed > STREAM_LONGER_THAN) {
                if (probe) {
                    clip->source = Clip::Source::Vorbis;
                    clip->srcRate = int(stb_vorbis_get_info(probe).sample_rate);
                    clip->srcFrames = stb_vorbis_stream_length_in_samples(probe);
                } else {
                    clip->source = Clip::Source::Wav;
                    clip->wav = wav;
                    clip->srcRate = int(wav.rate);
                    clip->srcFrames = wav.frames;
                }
                clip->seconds = probed;
                ok = clip->srcFrames > 0;
                if (!ok) why = "empty stream";
            } else {
                ok = ogg ? loadOgg(found, clip->pcm, why) : loadWav(found, clip->pcm, why);
                clip->srcFrames = clip->pcm.size() / 2;
                clip->seconds = float(clip->srcFrames) / float(RATE);
            }
        }
        if (probe) stb_vorbis_close(probe);
        if (!ok) {
            std::cerr << "[audio] UNREADABLE " << found << ": " << why << " (that cue stays silent)\n";
            (info.essential ? missingEssential : missingOptional).push_back(&info);
            continue;
        }
        // Music offset (e.g. skip a 10 s intro). Never applied to effects or voice;
        // a track too short for it plays from the start.
        if (info.bus == Bus::Music && info.startAt > 0.0f) {
            if (clip->seconds >= info.startAt + MIN_SECONDS_AFTER_OFFSET)
                clip->startFrame = size_t(double(info.startAt) * clip->srcRate);
            else
                std::cout << "[audio] " << info.name << " is only " << clip->seconds << " s: playing it from 0 s instead of "
                          << info.startAt << " s\n";
        }
        clips_[size_t(info.cue)] = clip;
        ++loaded;
    }
    std::cout << "[audio] " << loaded << " of " << TABLE.size() << " sounds loaded from " << dir_ << "/\n";
    verbose_ = std::getenv("TWGW_AUDIO_VERBOSE") != nullptr;
    if (verbose_) {
        for (const CueInfo& info : TABLE) {
            const auto& c = clips_[size_t(info.cue)];
            if (!c) continue;
            std::cout << "          " << info.name << " <- " << std::filesystem::path(c->path).filename().string() << "  "
                      << c->seconds << " s, " << (c->source == Clip::Source::Vorbis ? "streamed ogg"
                                                 : c->source == Clip::Source::Wav  ? "streamed wav"
                                                                                   : "in memory")
                      << (c->startFrame ? ", starts at " + std::to_string(double(c->startFrame) / c->srcRate) + " s" : "")
                      << "\n";
        }
    }
    auto list = [](const std::vector<const CueInfo*>& v) {
        for (const CueInfo* i : v)
            std::cout << "          " << i->name << (i->bus == Bus::Music ? ".ogg" : ".wav") << "  - " << i->trigger << "\n";
    };
    if (!missingEssential.empty()) {
        std::cout << "[audio] MISSING essential sounds (" << missingEssential.size() << "), these moments are silent:\n";
        list(missingEssential);
    }
    if (!missingOptional.empty()) {
        std::cout << "[audio] missing optional sounds (" << missingOptional.size() << "):\n";
        list(missingOptional);
    }
    for (const auto& [name, path] : files) {
        const std::string ext = lower(std::filesystem::path(name).extension().string());
        const std::string stem = name.substr(0, name.size() - ext.size());
        if ((ext == ".wav" || ext == ".ogg") && !used.count(name))
            std::cout << "[audio] NOTE: " << path << " does not match any sound name (see AUDIO_MANIFEST.md)\n";
        if (isUnconvertible(ext) && !files.count(stem + ".ogg"))
            std::cout << "[audio] WARNING: " << path << " is not converted yet: run tools/convert_audio.sh\n";
    }
    if (!missingEssential.empty() || !missingOptional.empty())
        std::cout << "[audio] Put the files in " << dir_ << "/ with exactly these names (.ogg or .wav).\n";

    worker_ = std::thread(&AudioManager::run, this);
}

void AudioManager::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

bool AudioManager::has(Cue c) const {
    return c != Cue::None && c != Cue::Count && clips_[size_t(c)] != nullptr;
}
float AudioManager::duration(Cue c) const { return has(c) ? clips_[size_t(c)]->seconds : 0.0f; }
int AudioManager::musicStarts(Cue c) const { return c == Cue::None ? 0 : musicStarts_[size_t(c)]; }

void AudioManager::send(const Command& c) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        commands_.push_back(c);
    }
    wake_.notify_one();
}

bool AudioManager::play(Cue c, float gain, float pitch) {
    if (!has(c)) return false;
    const CueInfo& info = cueInfo(c);
    if (info.bus == Bus::Music) { setMusic(c); return true; }
    if (info.loop) { startLoop(c); return true; }
    const auto now = std::chrono::steady_clock::now();
    auto& last = lastPlayed_[size_t(c)];
    if (last.time_since_epoch().count() != 0 &&
        std::chrono::duration<float>(now - last).count() < info.cooldown)
        return false;
    last = now;
    if (!available_) return false;
    Command cmd{Command::Play, c, info.gain * gain, 0.0f};
    cmd.pitch = pitch;
    send(cmd);
    if (verbose_) std::cout << "[sfx] " << info.name << (pitch != 1.0f ? " (pitch " + std::to_string(pitch) + ")" : "") << "\n";
    return true;
}

uint32_t AudioManager::playExclusive(Cue c, float fadeIn) {
    if (!has(c) || !available_) return 0;
    const uint32_t token = ++nextToken_;
    Command cmd{Command::Exclusive, c, cueInfo(c).gain, fadeIn};
    cmd.token = token;
    send(cmd);
    return token;
}
void AudioManager::stopExclusive(float fade) {
    if (available_) send({Command::StopExclusive, Cue::None, 0.0f, fade});
}
float AudioManager::exclusiveElapsed(uint32_t token) const {
    if (token == 0) return 0.0f;
    if (exclusiveEnded_.load() == token) return 1e9f;
    return exclusivePlaying_.load() == token ? exclusiveSeconds_.load() : 0.0f;
}
bool AudioManager::exclusiveFinished(uint32_t token) const { return token != 0 && exclusiveEnded_.load() == token; }

void AudioManager::pauseMusic(bool paused) {
    if (available_) send({Command::Pause, Cue::None, paused ? 1.0f : 0.0f, 0.0f});
}
void AudioManager::seekMusic(float seconds) {
    if (!available_) return;
    Command cmd{Command::Seek, Cue::None, 0.0f, 0.0f};
    cmd.pitch = seconds;
    send(cmd);
}

void AudioManager::startLoop(Cue c, float fade) {
    if (!has(c) || !available_) return;
    if (verbose_) std::cout << "[sfx] loop start " << cueInfo(c).name << "\n";
    send({Command::Loop, c, cueInfo(c).gain, fade});
}
void AudioManager::stopLoop(Cue c, float fade) {
    if (!available_) return;
    if (verbose_ && has(c)) std::cout << "[sfx] loop stop " << cueInfo(c).name << "\n";
    send({Command::StopCue, c, 0.0f, fade});
}

bool AudioManager::musicProtected() const { return protectedPlaying_.load() > 0 || protectWaiting_; }

void AudioManager::setMusic(Cue c, float fade, bool protect) {
    if (musicProtected() && !protect) {   // never cut the ending song; apply afterwards
        musicPending_ = c;
        pendingFade_ = fade;
        pendingQueued_ = true;
        return;
    }
    if (c == musicTarget_) return;
    musicTarget_ = c;
    pendingQueued_ = false;
    if (c != Cue::None && !has(c)) {
        static std::array<bool, size_t(Cue::Count)> warned{};
        if (!warned[size_t(c)]) {
            warned[size_t(c)] = true;
            std::cout << "[audio] music " << cueInfo(c).name << " is missing: this scene has no music\n";
        }
        if (available_) send({Command::Music, Cue::None, 0.0f, fade});
        return;
    }
    if (c != Cue::None) ++musicStarts_[size_t(c)];
    std::cout << "[audio] music -> " << (c == Cue::None ? "silence" : cueInfo(c).name) << "\n";
    if (!available_) {   // the output is not open yet: send it (with its protection) once it is
        resendMusic_ = true;
        resendProtect_ = protect;
        resendFade_ = fade;
        return;
    }
    resendMusic_ = false;
    if (protect && c != Cue::None) { protectWaiting_ = true; protectSentStarts_ = protectedStarted_.load(); }
    send({Command::Music, c, c == Cue::None ? 0.0f : cueInfo(c).gain, fade, protect});
}

void AudioManager::releaseProtected(Cue next, float fade) {
    protectWaiting_ = false;
    pendingQueued_ = false;
    if (available_) send({Command::Unprotect, Cue::None, 0.0f, 0.0f});
    musicTarget_ = Cue::Count;   // force the switch
    setMusic(next, fade, true);
    protectWaiting_ = false;
    if (available_) send({Command::Unprotect, Cue::None, 0.0f, 0.0f});
}

void AudioManager::setMusicDim(float level, float fade) {
    if (!available_) return;
    send({Command::Dim, Cue::None, std::clamp(level, 0.0f, 1.0f), fade});
}

void AudioManager::update(float) {
    if (resendMusic_ && available_) {
        resendMusic_ = false;
        const Cue c = musicTarget_;
        musicTarget_ = Cue::Count;   // force the send
        if (c != Cue::None) --musicStarts_[size_t(c)];   // a re-send is not a new start
        setMusic(c, resendFade_, resendProtect_);
    }
    // The protected song has been picked up by the mixer once its start count moves.
    if (protectWaiting_ && protectedStarted_.load() != protectSentStarts_) protectWaiting_ = false;
    if (pendingQueued_ && !musicProtected()) {
        pendingQueued_ = false;
        const Cue c = musicPending_;
        musicTarget_ = Cue::Count;
        setMusic(c, pendingFade_);
    }
}

void AudioManager::setVolume(Bus b, float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    busVolume_[size_t(b)].store(v);
    static const char* names[] = {"SFX", "music", "voice"};
    std::cout << "[audio] " << names[size_t(b)] << " volume " << int(std::lround(v * 100.0f)) << "%\n";
}
void AudioManager::toggleMute() {
    muted_.store(!muted_.load());
    std::cout << "[audio] " << (muted_.load() ? "muted" : "unmuted") << "\n";
}

// ------------------------------------------------------------ mixer thread ---
void AudioManager::mix(float* out, size_t frames) {
    std::fill(out, out + frames * 2, 0.0f);
    int voiceBus = 0;
    for (const auto& v : voices_)
        if (v->bus == Bus::Voice && !v->stopAtZero) ++voiceBus;
    const float duckTarget = voiceBus > 0 ? 0.35f : 1.0f;
    const float duckStep = 1.0f / (0.25f * RATE);
    const float master = muted_.load() ? 0.0f : 1.0f;
    const float vol[3] = {busVolume_[0].load(), busVolume_[1].load(), busVolume_[2].load()};
    for (auto& v : voices_) {
        if (musicPaused_ && v->bus == Bus::Music) continue;   // paused music holds its place
        const float busGain = vol[size_t(v->bus)] * master;
        for (size_t f = 0; f < frames; ++f) {
            float l = 0.0f, r = 0.0f;
            if (!v->next(l, r)) { v->done = v->ended = true; break; }
            if (v->gain != v->target) {
                if (v->gain < v->target) v->gain = std::min(v->target, v->gain + v->step);
                else v->gain = std::max(v->target, v->gain - v->step);
            }
            float g = v->gain * busGain;
            if (v->bus == Bus::Music) g *= duck_ * dim_;
            out[f * 2] += l * g;
            out[f * 2 + 1] += r * g;
            if (v->stopAtZero && v->gain <= 0.0f) { v->done = true; break; }
        }
    }
    // Duck and dim glide per block (smooth enough at 512-frame blocks).
    const float blockStep = duckStep * float(frames);
    duck_ = duck_ < duckTarget ? std::min(duckTarget, duck_ + blockStep) : std::max(duckTarget, duck_ - blockStep);
    const float dimStep = dimRate_ * float(frames);
    dim_ = dim_ < dimTarget_ ? std::min(dimTarget_, dim_ + dimStep) : std::max(dimTarget_, dim_ - dimStep);
    // Bookkeeping for voices that finished: resumable music remembers where it
    // faded out, an exclusive clip that played to its end reports it.
    for (const auto& v : voices_) {
        if (!v->done) continue;
        if (v->bus == Bus::Music && cueInfo(v->cue).resume)
            resumeAt_[size_t(v->cue)] = v->ended ? 0.0 : v->position();
        if (v->exclusive && v->ended) exclusiveEnded_.store(v->token);
    }
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [](const auto& v) { return v->done; }), voices_.end());
    int prot = 0;
    float musicAt = -1.0f;
    uint32_t exclusiveToken = 0;
    float exclusiveSeconds = 0.0f;
    for (const auto& v : voices_) {
        if (v->isProtected) ++prot;
        if (v->exclusive && !v->stopAtZero) { exclusiveToken = v->token; exclusiveSeconds = v->elapsedSeconds(); }
        if (v->bus == Bus::Music && !v->stopAtZero) musicAt = float(v->position() / std::max(1, v->clip->srcRate));
    }
    musicSeconds_.store(musicAt);
    voicesPlaying_.store(voiceBus);
    protectedPlaying_.store(prot);
    exclusiveSeconds_.store(exclusiveSeconds);
    exclusivePlaying_.store(exclusiveToken);
    // Soft limiter so many overlapping sounds never clip harshly.
    for (size_t i = 0; i < frames * 2; ++i) {
        const float x = out[i];
        out[i] = std::abs(x) < 0.8f ? x : std::copysign(0.8f + 0.2f * std::tanh((std::abs(x) - 0.8f) / 0.2f), x);
    }
}

void AudioManager::run() {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) { std::cerr << "[audio] output unavailable: " << snd_strerror(rc) << " (the game runs silently)\n"; return; }
    rc = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED, 2, RATE, 1, 60000);
    if (rc < 0) {
        std::cerr << "[audio] device setup failed: " << snd_strerror(rc) << " (the game runs silently)\n";
        snd_pcm_close(pcm);
        return;
    }
    available_ = true;
    constexpr size_t FRAMES = 512;
    std::vector<float> mixed(FRAMES * 2);
    std::vector<int16_t> output(FRAMES * 2);
    auto fadeStep = [](float fade, float span) { return fade <= 0.0f ? 1e9f : std::max(span, 1e-4f) / (fade * RATE); };
    auto fadeOut = [&](Voice& v, float fade) {
        v.target = 0.0f;
        v.stopAtZero = true;
        v.step = fadeStep(fade, v.gain);
    };
    while (true) {
        std::deque<Command> cmds;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (voices_.empty())
                wake_.wait_for(lock, std::chrono::milliseconds(20), [&] { return stopping_ || !commands_.empty(); });
            if (stopping_) break;
            cmds.swap(commands_);
        }
        for (const Command& c : cmds) {
            auto start = [&](Cue cue, float gain, float fade, bool loop, float pitch = 1.0f) -> Voice* {
                auto v = std::make_unique<Voice>();
                v->cue = cue;
                v->bus = cueInfo(cue).bus;
                v->clip = clips_[size_t(cue)];
                v->loop = loop;
                if (!v->open()) return nullptr;
                v->rate = double(v->clip->srcRate) / RATE * std::clamp(pitch, 0.25f, 4.0f);
                v->gain = fade > 0.0f ? 0.0f : gain;
                v->target = gain;
                v->step = fadeStep(fade, gain);
                voices_.push_back(std::move(v));
                return voices_.back().get();
            };
            switch (c.type) {
                case Command::Play: {
                    // Priority: music, loops and portal clips always keep playing; when
                    // the pool is full the oldest one-shot effect makes room.
                    if (voices_.size() >= MAX_VOICES) {
                        auto oldest = std::find_if(voices_.begin(), voices_.end(), [](const auto& v) {
                            return v->bus == Bus::Sfx && !v->loop && !v->exclusive;
                        });
                        if (oldest == voices_.end()) break;
                        voices_.erase(oldest);
                    }
                    start(c.cue, c.gain, 0.0f, false, c.pitch);
                    break;
                }
                case Command::Loop: {
                    bool alive = false;
                    for (auto& v : voices_)
                        if (v->cue == c.cue && !v->stopAtZero) alive = true;
                        else if (v->cue == c.cue) { v->stopAtZero = false; v->target = c.gain; v->step = fadeStep(c.fade, c.gain); alive = true; }
                    if (!alive) start(c.cue, c.gain, c.fade, true);
                    break;
                }
                case Command::StopCue:
                    for (auto& v : voices_)
                        if (v->cue == c.cue) fadeOut(*v, c.fade);
                    break;
                case Command::Music: {
                    for (auto& v : voices_)
                        if (v->bus == Bus::Music && !v->stopAtZero) fadeOut(*v, c.fade);
                    if (c.cue != Cue::None) {
                        Voice* v = start(c.cue, c.gain, c.fade, cueInfo(c.cue).loop);
                        if (v) {
                            const double resume = cueInfo(c.cue).resume ? resumeAt_[size_t(c.cue)] : 0.0;
                            v->seek(resume > 0.0 ? size_t(resume) : v->clip->startFrame);
                        }
                        if (v && c.protect) {
                            v->isProtected = true;
                            protectedPlaying_.store(1);   // visible at once, before the next mix
                            protectedStarted_.fetch_add(1);
                        }
                    }
                    break;
                }
                case Command::Unprotect:
                    for (auto& v : voices_) v->isProtected = false;
                    break;
                case Command::Dim:
                    dimTarget_ = c.gain;
                    dimRate_ = c.fade <= 0.0f ? 1.0f : 1.0f / (c.fade * RATE);
                    break;
                case Command::Exclusive: {
                    for (auto& v : voices_)
                        if (v->exclusive && !v->stopAtZero) fadeOut(*v, 0.08f);
                    if (Voice* v = start(c.cue, c.gain, c.fade, false)) {
                        v->exclusive = true;
                        v->token = c.token;
                        exclusivePlaying_.store(c.token);
                        exclusiveSeconds_.store(0.0f);
                    }
                    break;
                }
                case Command::StopExclusive:
                    for (auto& v : voices_)
                        if (v->exclusive && !v->stopAtZero) fadeOut(*v, c.fade);
                    exclusivePlaying_.store(0);
                    break;
                case Command::Pause:
                    musicPaused_ = c.gain > 0.5f;
                    break;
                case Command::Seek:
                    for (auto& v : voices_)
                        if (v->bus == Bus::Music && !v->stopAtZero)
                            v->seek(size_t(std::max(0.0f, c.pitch) * float(v->clip->srcRate)));
                    break;
            }
        }
        if (voices_.empty()) {
            protectedPlaying_.store(0);
            voicesPlaying_.store(0);
            exclusivePlaying_.store(0);
            continue;
        }
        mix(mixed.data(), FRAMES);
        for (size_t i = 0; i < output.size(); ++i) output[i] = int16_t(std::clamp(mixed[i], -1.0f, 1.0f) * 32767.0f);
        snd_pcm_sframes_t written = snd_pcm_writei(pcm, output.data(), FRAMES);
        if (written < 0) {
            rc = snd_pcm_recover(pcm, int(written), 1);
            if (rc < 0) std::cerr << "[audio] playback error: " << snd_strerror(rc) << "\n";
        }
    }
    voices_.clear();
    snd_pcm_drop(pcm);
    snd_pcm_close(pcm);
}

// ------------------------------------------------------------- manifest ---
bool writeAudioManifest(const std::string& path) {
    std::ofstream out(path);
    if (!out) return false;
    out << "# Audio manifest - The Wish Gone Wrong\n\n"
           "This file is generated from the cue table in `src/audio.cpp` "
           "(`./build/model_viewer --write-audio-manifest`), so it always matches the game.\n\n"
           "## Where to put the files\n\n"
           "Put every file directly in **`assets/audio/`** with **exactly** the file name below. "
           "The game loads them automatically at start-up; no code changes are needed. "
           "Names are not case-sensitive.\n\n"
           "## Formats\n\n"
           "* **`.ogg` (Ogg Vorbis)** - recommended for music (streamed while playing, small files).\n"
           "* **`.wav`** - recommended for sound effects: PCM 8/16/24/32-bit or 32-bit float, "
           "mono or stereo, any sample rate (resampled to 44.1 kHz on load).\n"
           "* Every sound accepts either extension: `snap.wav` or `snap.ogg`. If both exist, `.ogg` is used.\n"
           "* **M4A / MP3 / AAC / FLAC** are converted automatically: every build runs `tools/convert_audio.sh`, which "
           "writes `name.ogg` next to `name.m4a` (the original is kept and never modified). Run the script by hand "
           "after adding a file without rebuilding. An unconverted file is reported at start-up, never silently ignored.\n"
           "* Music and anything longer than 12 s are streamed from disk (WAV or Ogg); short effects are decoded once.\n"
           "* **Music offset**: every music track starts at **10 s** (`startAt` in the cue table, per track; loops return "
           "there too). A track shorter than its offset + 5 s plays from 0 s. Effects, voice lines and portal clips "
           "always play from the start.\n"
           "* Placeholder effects were synthesised by `tools/make_placeholder_sfx.py` (listed in `.placeholder_sfx`); "
           "put your own file with the same name over any of them.\n\n"
           "## Missing files\n\n"
           "Nothing crashes when a file is missing: that moment is silent and the terminal lists every missing file "
           "at start-up (essential first). Run `./build/model_viewer --audio-check` to see the list without starting the game.\n\n"
           "**Essential** = the experience feels incomplete without it. **Optional** = extra polish.\n\n"
           "## Volume (while the game runs)\n\n"
           "F5 / F6 music down / up, F7 / F8 sound effects down / up, F9 mute. Start-up defaults: "
           "`TWGW_MUSIC_VOLUME`, `TWGW_SFX_VOLUME`, `TWGW_VOICE_VOLUME` (0..1). "
           "`TWGW_AUDIO_VERBOSE=1` lists which file each sound uses and logs every sound as it plays.\n\n"
           "## Portal clips\n\n"
           "Each portal has its own clip. A hand on a portal plays a soft chime at once and, after 0.3 s, the clip. "
           "Locked and COMING SOON portals play it while the hand stays and stop when it leaves; they never open. "
           "An open portal opens when its clip has finished (its ring fills with the clip); leaving earlier stops the "
           "clip and cancels. ENTER while a hand is on an open portal enters it at once and skips the clip. "
           "The music is lowered while a clip plays.\n\n"
           "## About the film clips\n\n"
           "The game never generates or imitates a voice: the portal clips are your own recordings. "
           "There is no narrator. While a portal clip plays, the music is lowered automatically.\n";
    std::string group;
    for (const CueInfo& i : TABLE) {
        if (group != i.group) {
            group = i.group;
            out << "\n## " << group << "\n\n"
                << "| Filename | Type | What it should sound like | Trigger | Loop? | Suggested duration | Priority |\n"
                << "|---|---|---|---|---|---|---|\n";
        }
        const char* type = i.bus == Bus::Music ? MUS : i.bus == Bus::Voice ? VOX : SFX;
        std::string file = std::string("`") + i.name + (i.bus == Bus::Music ? ".ogg" : ".wav") + "`";
        if (i.aliases[0]) {
            file += " (also accepted: ";
            bool first = true;
            for (const auto& a : splitAliases(i.aliases)) {
                file += (first ? "" : ", ") + std::string("`") + a + (i.bus == Bus::Music ? ".ogg" : ".wav") + "`";
                first = false;
            }
            file += ")";
        }
        out << "| " << file << " | " << type << " | " << i.purpose << " | " << i.trigger << " | "
            << (i.loop ? "Yes" : "No") << " | " << i.duration << " | " << (i.essential ? "**Essential**" : "Optional")
            << " |\n";
    }
    out << "\n## Checklist\n\n";
    for (const bool essential : {true, false}) {
        out << (essential ? "### Essential\n\n" : "\n### Optional\n\n");
        for (const CueInfo& i : TABLE)
            if (i.essential == essential)
                out << "- [ ] `assets/audio/" << i.name << (i.bus == Bus::Music ? ".ogg" : ".wav") << "`\n";
    }
    return true;
}
