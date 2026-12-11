## The Wish Gone Wrong 🪔

An Augmented Reality simulation and interactive mini-game experience inspired by the Egyptian movie **طير إنت**.

The project turns the movie's magical and humorous atmosphere into a collection of interactive AR scenes. You stand in front of a phone camera, snap your fingers to summon a magic lamp, touch it to wake it up, and choose a wish from the portals it releases. Each wish is its own themed mini-game, played entirely with hand gestures.

---

## 🎬 Gameplay Video

<!-- Put the video link between the parentheses below, e.g. (https://youtu.be/...) -->
[▶ Watch the gameplay video](https://drive.google.com/drive/folders/1CCag3oS3OMMoxeNolV6A-ihuZGHG52am?usp=sharing)

---

## 🎮 The Experience

1. **Snap** your fingers: magical smoke swirls up and the lamp materialises inside it.
2. **Touch the lamp** to wake it: it glows, trembles and releases a golden energy pulse.
3. **Eight portals** fly out of the lamp. Rest your hand inside one to choose it.
4. A short **cinematic** introduces the wish (title, caption and instruction).
5. The portal swallows the view and the **mini-game** begins.
6. **Swipe up** to return to the portals.

### The portals

| Portal | Theme | State |
|---|---|---|
| **RICH RICH** | Gold, coins, a 3D mall | ✅ Playable |
| **CUTIE PATPOTI** | Rose gold, hearts | ✅ Playable |
| **THE FINAL TREAT** | Violet, arcane seals | 🔒 Unlocks after RICH RICH and CUTIE PATPOTI |
| **SO WHAT?** | Captain Micho's gym | ⏳ Coming soon |
| **TOXIC MASCULINITY** | El Kabeer Awy, toxic green | ⏳ Coming soon |
| **G&D** | H. Dabour, neon vinyl | ⏳ Coming soon |
| **INDIAN BRODER** | Saffron and teal mandala | ⏳ Coming soon |
| **LEH?** | Hasan Shehata | ⏳ Coming soon |

Each portal has its own shader, particles, glowing frame, title, hover response and selection effect. Locked and coming-soon portals react to your hand but never start a game. Completed portals get a gold badge.

Each portal also has its own film clip. Rest a hand on a portal: a soft chime answers at once and the clip starts. A locked or coming-soon portal plays it while your hand stays and stops when you leave. An open portal fills its ring with the clip and opens when the clip ends; leave earlier and it stops and cancels. **ENTER** while a hand is on an open portal enters it immediately and skips the clip.

### The mini-games

- **RICH RICH** — inside a 3D mall, a cashier hands out Egyptian pound coins and notes one at a time. **Make a fist** to pull the money towards your hand and **open your hand** to push it away. Coins go into the treasure chest, notes into the wallet.
- **CUTIE PATPOTI** — hearts float up through a dreamy rose haze. Touch the pink hearts with a fingertip to fill the love meter; golden hearts count double, broken hearts take a point away.
- **THE FINAL TREAT** — Beheeg helps Mared with his certificate. Pinch magic seals and place them in their numbered circles to complete the three parts of the certificate (the name, the signatures, the official seal).
- **Ending** — completing THE FINAL TREAT starts the final cinematic: the certificate is stamped, the ending song plays, and you can return to the portals or restart the story.

---

## Technologies

| Technology | Purpose |
|---|---|
| C++17 | Main application, story flow and game logic |
| OpenGL 4.6 | Real-time rendering (PBR lamp, shader portals, particles, UI) |
| GLFW | Window management |
| GLAD | OpenGL function loading |
| GLM | 3D mathematics |
| Assimp | 3D model importing (`.glb`) |
| Python | Computer vision processing |
| OpenCV | Camera capture, image processing, ArUco marker pose |
| MediaPipe | Two-hand landmark detection |
| Android phone (IP Webcam) | Camera, streamed over Wi-Fi / USB tethering |
| TCP / UDP networking | Camera frames, hand landmarks, marker pose, hand masks |
| ALSA + stb_vorbis | Audio playback (WAV and Ogg Vorbis, music streamed) and snap detection |
| ffmpeg (build time only) | Converts M4A / MP3 / FLAC to Ogg next to the original (`tools/convert_audio.sh`) |
| CMake / CTest | Build system and tests |

---

## Current Project Structure

```text
TheWishGoneWrong/
│
├── assets/
│   ├── audio/            # sounds, music, portal clips (see AUDIO_MANIFEST.md)
│   ├── fonts/            # DejaVu fonts for the UI
│   ├── models/           # lamp.glb, mall.glb
│   └── textures/
│
├── include/
│   └── network_config.h  # shared default ports
│
├── src/
│   ├── model_viewer.cpp  # networking, AR rendering, story stages, autoplay
│   ├── gestures.*        # pinch / open / fist, swipe-up, dwell buttons
│   ├── portals.*         # the eight portals, lock / unlock
│   ├── rich_game.*       # RICH RICH
│   ├── cutie_game.*      # CUTIE PATPOTI
│   ├── spell_game.*      # THE FINAL TREAT
│   ├── audio.*           # AudioManager: SFX, music, portal clips
│   ├── game_events.h     # game events -> sounds and progress
│   ├── particles.*       # smoke, sparks, glow, hearts
│   └── ui.*, gfx.*       # text, panels, icons, shader helpers
│
├── python/
│   ├── phone_sender.py   # phone video, hand tracking, marker pose
│   ├── calibrate_camera.py, make_marker.py
│   └── requirements-phone.txt
│
├── tests/                # gesture and audio tests
├── tools/
│   ├── convert_audio.sh          # M4A / MP3 / FLAC -> Ogg (runs on every build)
│   └── make_placeholder_sfx.py   # soft placeholder sound effects
├── CMakeLists.txt
├── README.md
└── README_ANDROID_REBUILD.md   # full setup, run and troubleshooting guide
```

---

## Quick Start

```bash
# Build
cmake -S . -B build && cmake --build build -j
ctest --test-dir build            # gesture + audio tests

# Run (two terminals)
./build/model_viewer
.venv/bin/python python/phone_sender.py
```

Phone setup, ports, the network protocol and troubleshooting are in [README_ANDROID_REBUILD.md](README_ANDROID_REBUILD.md).

Testing without the phone:
- `TWGW_AUTOPLAY=1 ./build/model_viewer` plays the whole experience with synthetic hands.
- `TWGW_START=portals|unlock|rich|cutie|treat|ending ./build/model_viewer` jumps to a stage.
- `./build/model_viewer --audio-check` lists which audio files are present or missing
  (`TWGW_AUDIO_VERBOSE=1` also shows which file each sound uses, and logs every sound while playing).
- `TWGW_MUSIC_VOLUME=0 TWGW_SFX_VOLUME=0 TWGW_VOICE_VOLUME=0` runs silently (e.g. with autoplay).

---

# Development Progress

## Phase 1 — Technical Prototyping
**Status: ✅ Done**

### 3D Rendering
- [x] Set up OpenGL.
- [x] Configure GLFW and GLAD.
- [x] Integrate GLM.
- [x] Load 3D models using Assimp.
- [x] Load model textures and materials.
- [x] Finalize model orientation and camera perspective.

### Computer Vision
- [x] Set up Python environment.
- [x] Integrate OpenCV.
- [x] Integrate MediaPipe.
- [x] Detect hand landmarks.
- [x] Test pinch detection.
- [x] Two-hand tracking (each hand keeps its own slot).
- [x] Gesture recognition.

### Camera Integration
- [x] Capture webcam frames.
- [x] Stream camera frames to the C++ application.
- [x] Display the camera feed as the application background.
- [x] Replace the laptop webcam with a mobile phone camera.
- [x] Transfer the mobile camera feed over Wi-Fi (and USB tethering).
- [ ] Improve camera resolution and streaming quality.
- [ ] Measure and optimize latency and frame stability on the phone.

### Communication
- [x] Establish Python–C++ communication.
- [x] Transfer hand tracking data through UDP (two hands per packet).
- [x] Transfer camera frames through length-prefixed TCP.
- [x] Automatic renderer discovery over UDP.
- [x] Marker pose and hand mask / depth channels.
- [ ] Synchronize camera frames and hand tracking data.

---

## Phase 2 — Gesture Recognition System
**Status: ✅ Done (tuning on the phone in progress)**

- [x] Detect and track two hands independently.
- [x] Recognize static hand poses (pinch, open palm, fist).
- [x] Recognize dynamic gestures (finger snap, swipe up).
- [x] Snap detection with the microphone and the camera.
- [x] Gesture states with hysteresis and smoothing filters.
- [x] Reduce accidental activation (dwell buttons, cooldowns).
- [x] Gesture tests that run without a camera.
- [ ] Tune thresholds against live phone tracking.

---

## Phase 3 — AR Environment & Interaction Framework
**Status: ✅ Done**

- [x] Scene / stage management (snap → summon → lamp → portals → games → ending).
- [x] Scene transitions (smoke, portal zoom, rising veil, cinematics).
- [x] Marker anchoring with ArUco and hand occlusion.
- [x] Gesture-controlled object manipulation (pull, push, pinch and carry).
- [x] Particle system (smoke, sparks, glow, hearts).
- [x] Shader-based portals and UI with a consistent visual style.
- [x] Autoplay mode that drives the whole experience with synthetic hands.

---

## Phase 4 — Themed Scenes & Mini-Games
**Status: 🚧 In progress — 3 of 8 wishes built**

- [x] Eight portals with unique visual identities.
- [x] RICH RICH (mall, cashier, Egyptian money, fist / open-hand forces).
- [x] CUTIE PATPOTI (hearts and the love meter).
- [x] THE FINAL TREAT (Mared's certificate), locked until both wishes are completed.
- [x] Progression, unlock animation and the final cinematic.
- [ ] SO WHAT?
- [ ] TOXIC MASCULINITY
- [ ] G&D
- [ ] INDIAN BRODER
- [ ] LEH?

---

## Phase 5 — Audio & Immersion
**Status: ✅ Done; placeholder effects in use**

- [x] Central AudioManager: sound effects, music and portal clips on separate volumes.
- [x] Fades, crossfades, music ducking under the portal clips.
- [x] Per-sound cooldowns; music never restarts within a scene.
- [x] The ending song is never cut by a transition.
- [x] Missing audio files never crash the game and are listed at start-up.
- [x] Audio manifest listing every file name, purpose and trigger ([assets/audio/AUDIO_MANIFEST.md](assets/audio/AUDIO_MANIFEST.md)).
- [x] Visual feedback for every user action.
- [x] One film clip per portal; open portals open when their clip ends, ENTER skips it.
- [x] Instrumental music in the portal world and the games; the vocal song for the ending (all skip their first 10 s, per-track setting).
- [x] Portal-world music resumes where it left off instead of restarting.
- [x] M4A converted to Ogg at build time; long tracks streamed from disk.
- [x] Soft synthesised placeholder effects for every action (`tools/make_placeholder_sfx.py`), replaceable by real recordings.
- [ ] Optional: replace placeholder effects with recorded sounds.

---

## Phase 6 — Integration & Optimization
**Status: 🚧 In progress**

- [x] Connect all scenes into one experience.
- [x] Implement the complete experience flow.
- [x] Rendering performance (about 9 ms per frame on the development laptop).
- [ ] Reduce camera and gesture latency.
- [ ] Test different lighting conditions.
- [ ] Improve tracking reliability on the phone.
- [ ] Prepare the final demonstration.

---

## Final Goal

Create a collection of interactive AR scenes inspired by **طير إنت**, combining:

- Augmented Reality.
- Real-time 3D graphics.
- Computer vision.
- Hand gesture recognition.
- Interactive mini-games.
- Audio and visual effects.

The goal is not simply to recreate scenes from the movie, but to turn its themes and atmosphere into an interactive experience.

---

**Current focus:** testing the full experience live on the phone and designing the five coming-soon wishes.

*Work in progress. Three wishes granted, five to go.* 🪔
