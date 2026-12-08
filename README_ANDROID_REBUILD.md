# The Wish Gone Wrong — Android Camera + Hand Interaction Rebuild

This is an interactive AR prototype for the existing Ubuntu / C++ OpenGL project.

## What this version implements

- Android phone camera streamed over the same Wi-Fi using the **IP Webcam** Android app.
- Python reads the phone's MJPEG stream in its normal, unmirrored orientation.
- MediaPipe tracks **up to two hands** (`TWGW_MAX_HANDS`, default 2). Inference
  runs on a worker thread so the video stream never waits for it, and each hand
  keeps its slot (hand 1 / hand 2) while it stays in view.
- Video frames travel to C++ over length-prefixed TCP; hands over the unchanged
  H2PK UDP packet. Pinch, open palm, fist and swipe are classified in C++ from
  the 21 landmarks, so the protocol did not change.
- The story: **snap** -> soft particle smoke swirls up and the lamp materialises
  through it -> the smoke clears -> **touch the lamp** to wake it (warm glow,
  a tremble and a golden energy pulse) -> **eight portals** emerge from the
  lamp -> rest a hand inside a playable portal for 1.5 s -> a short **narrator
  cinematic** -> the portal swallows the view -> mini-game -> **swipe up** to
  return to the portals.
- The eight portals, each with its own shader, particles, frame and title:

  | Portal | State |
  |---|---|
  | **RICH RICH** (gold, coins) | playable |
  | **CUTIE PATPOTI** (rose gold, hearts) | playable |
  | **THE FINAL TREAT** (violet, arcane seals) | locked until both games above are completed, then an unlock animation |
  | **SO WHAT?** (Captain Micho's gym) | coming soon |
  | **TOXIC MASCULINITY** (El Kabeer Awy, toxic green) | coming soon |
  | **G&D** (H. Dabour, neon vinyl) | coming soon |
  | **INDIAN BRODER** (saffron mandala) | coming soon |
  | **LEH?** (football) | coming soon |

  Touching a locked or coming-soon portal gives sound and visual feedback and
  never starts a game. Completed portals carry a gold check badge.
- **RICH RICH** (in your mall): the cashier serves one coin or note
  at a time. **Make a fist** to pull it towards your hand, **open your hand** to
  push it away; steer coins into the treasure chest and notes into the wallet.
  12 pieces win.
- **CUTIE PATPOTI**: hearts float up through a rose haze. Touch the pink
  hearts with a fingertip to fill the love meter; golden hearts count double;
  broken hearts take a point away. Fill the meter (14) to win.
- **THE FINAL TREAT** (Beheeg helps Mared with his certificate): pinch a magic
  seal and drop it into its numbered circle. Three parts: the name, the
  signatures, the official seal. Completing it starts the **final cinematic**:
  the certificate is stamped, the ending song plays (if you provide it) and
  you choose PORTALS or RESTART.
- Progress is kept for the session (`TWGW_PROGRESS=progress.txt` also saves it
  between runs). `F10` resets it.
- **Audio**: one AudioManager plays every sound effect, music track and
  narrator line from `assets/audio/` by file name. See
  [`assets/audio/AUDIO_MANIFEST.md`](assets/audio/AUDIO_MANIFEST.md).

## Important limitations (honest)

This uses a phone RGB camera, not a depth camera. Portal hovering, money attraction and rune grabbing are 2D screen-space interactions; phone and camera placement affect tracking quality. Every stage and gesture has been exercised with synthetic hands (autoplay and the gesture tests), but the pinch, swipe and snap thresholds still need tuning against live phone tracking.

## 1. Project layout

- `src/model_viewer.cpp` – networking, lamp rendering, the story stages, autoplay
- `src/gestures.*` – pinch / open / fist classification, swipe-up detector, dwell buttons
- `src/particles.*` – the soft particle system (smoke, glow, sparks, motes)
- `src/portals.*` – the eight shader portals, dwell selection, lock / unlock
- `src/rich_game.*` – "RICH RICH"
- `src/cutie_game.*` – "CUTIE PATPOTI"
- `src/spell_game.*` – "THE FINAL TREAT"
- `src/audio.*` – AudioManager and the cue table (every sound's file name)
- `src/game_events.h` – events the games report (mapped to sounds in one place)
- `src/ui.*`, `src/gfx.*` – SDF text, panels, rings, icons; shader helpers
- `tests/gesture_tests.cpp` – gesture tests (no window or phone needed)
- `assets/fonts/` – DejaVu fonts used by the UI (free licence included)
- `python/phone_sender.py` – phone video, hand tracking and marker pose
- `assets/models/lamp.glb` – the lamp
- `assets/audio/` – sounds, music and narrator lines (see `AUDIO_MANIFEST.md`)

### The wish worlds

The rich wish takes place in your 3D mall (`assets/models/mall.glb`) drawn over a
shader backdrop:

- **Mall (rich wish):** your `mall.glb` model in its own colours, under
  neutral white light with a slow look-around, over an evening glow with
  colourful shop lights and sparkles.
  In the mall, hold **Shift** and use W/A/S/D/Q/E to move the view, the arrows to
  look around and `[` / `]` to zoom; **Shift+P** saves it to `assets/models/mall.cam`.
- **Entering a world:** a white flash, then a glowing ring opens the scene
  with warp streaks and the lights switch on one by one. Then rest your hand on
  START (or snap) to begin.
- **Your hand:** a glowing hand is drawn from the tracked landmarks, so it is
  always visible in the scene; the real hand from the camera is laid on top
  when its mask is available.
- **Money:** stylised Egyptian pound notes (10, 20, 50, 100, 200) drawn by the
  money shader (a mosque and Western numerals on the front, pyramids and
  Arabic-Indic numerals on the back) and bimetallic 1-pound coins. The counter
  adds up each deposit in EGP.

### Files you add

| What | Where |
|---|---|
| Mall model | `assets/models/mall.glb` |
| Sounds, music, narrator | `assets/audio/<name>.wav` or `.ogg`, names in `assets/audio/AUDIO_MANIFEST.md` |

`./build/model_viewer --audio-check` lists which sound files are present and
which are missing; `./build/model_viewer --write-audio-manifest` regenerates the
manifest. Volume while running: `F5`/`F6` music, `F7`/`F8` effects, `F9` mute.
The old names `1.wav` (summon narration) and `wish_rich.wav` still work.

**Quick testing without the phone:**

- `TWGW_START=awaken|portals|unlock|rich|cutie|treat|ending ./build/model_viewer`
  jumps ahead (`unlock` = portals with both first wishes done, so the unlock plays).
- `TWGW_AUTOPLAY=1 ./build/model_viewer` plays the whole experience with
  synthetic hands that go through the same filters and gesture code as real
  ones: snap, summon, lamp touch, a coming-soon and the locked portal (neither
  opens), Rich Rich (one push, one wrong deposit), Cutie Patpoti, the unlock,
  The Final Treat (one wrong seal), the ending and back to the portals. Add `TWGW_AUTOPLAY_QUIT=1` to close when it is done.
- `TWGW_SCREENSHOT=shot.png` saves a frame after `TWGW_SCREENSHOT_AFTER`
  seconds (default 3) and quits; `TWGW_SHOTS=5,10,12.5` with
  `TWGW_SHOT_PREFIX=out/shot_` saves several; `TWGW_QUIT_AFTER=30` quits.
- `./build/gesture_tests` (or `ctest --test-dir build`) runs the gesture tests.

## 2. Android phone setup

1. Install **IP Webcam** on Android.
2. Connect the phone and laptop to the same Wi-Fi network.
3. Open IP Webcam and choose **Start server**.
4. The app serves its video stream on the local network (normally port `8080`).
5. Start `python/phone_sender.py`; it searches the connected IPv4 subnet for the
   phone's `/video` MJPEG endpoint. No phone or laptop address needs to be edited.
6. Keep the phone screen awake and leave the IP Webcam server running.

If Wi-Fi client isolation blocks automatic discovery, set
`TWGW_PHONE_STREAM_URL=http://PHONE_IP:8080/video` for that run. If the phone's
HTTP port was changed, set `TWGW_PHONE_CAMERA_PORT` to the new port. These
overrides are optional and are not stored in the project.

## 3. Python environment

From the project root:

```bash
source .venv/bin/activate
pip install -r python/requirements-phone.txt
```

The project previously used MediaPipe 0.10.21. These pinned versions are intended to keep its `mp.solutions.hands` API available.

## 4. Build the C++ application

Dependencies: GLAD (bundled), GLFW, GLM, Assimp, OpenCV, ALSA, stb_image and
stb_truetype (`libstb-dev`). No new libraries were added.

```bash
cmake -S . -B build
cmake --build build -j
./build/gesture_tests
```

The model must exist at `assets/models/lamp.glb`.

## 5. Run (two terminals)

Terminal 1 — start the OpenGL renderer first so its TCP/UDP ports are listening:

```bash
cd ~/TheWishGoneWrong
./build/model_viewer
```

Terminal 2 — start the phone sender:

```bash
cd ~/TheWishGoneWrong
source .venv/bin/activate
python python/phone_sender.py
```

The Python preview shows the phone feed, the tracked hand landmarks, fingertip, and marker status. The OpenGL window shows the same camera feed.

The renderer listens on all laptop network interfaces. Default ports are
centralized in `include/network_config.h` and `python/network_config.py`; optional
overrides are `TWGW_DISCOVERY_PORT` (5010), `TWGW_CAMERA_PORT` (5006),
`TWGW_HANDS_PORT` (5005), `TWGW_MARKER_PORT` (5007), and
`TWGW_OCCLUSION_PORT` (5008). Set a port override in both process environments
if a port conflict requires it. `TWGW_RENDERER_HOST` bypasses laptop discovery
for an intentional fixed-host setup; normally leave it unset.

The renderer title reports whether fresh phone video, hand packets, and hand
mask/depth packets are arriving. The sender terminal and preview show the
separately discovered phone stream and laptop renderer address. TCP channels
retry after a connection drop. UDP discovery needs both devices on a LAN that
allows broadcast; the sender also probes loopback for the common case where it
runs on the laptop itself.

## 6. Interaction test

1. **Snap.** Snap your fingers. The laptop microphone listens for the click,
   and the camera watches both hands for a thumb + middle finger pinch that
   springs open. (`Space` = test snap.) If snaps are missed or claps trigger
   it, set `TWGW_SNAP_THRESHOLD` (default `0.03`; lower = more sensitive).
2. **Summoning.** Smoke swirls up from the marker (or the centre of the view
   without one), the lamp materialises inside it and the smoke clears.
3. **Awakening.** The lamp glows, trembles and releases a golden pulse.
4. **Portals.** Eight portals rise out of the lamp. Point into a playable one
   and hold still: a ring fills over 1.5 s. Locked / coming-soon portals shake
   and play a "not yet" sound. (`1`-`8` = test touch, `U` = mark both games
   done to test the unlock.)
5. **Cinematic.** The world dims, the portal moves to the centre, the title,
   a caption and the instruction appear while the narrator line plays; then
   the portal swallows the view.
6. **RICH RICH.** Rest a hand on START (or snap / `Enter`). Fist =
   pull the money, open hand = push it. Coins to the chest, notes to the wallet.
7. **CUTIE PATPOTI.** Touch the pink hearts, avoid the broken ones.
8. **THE FINAL TREAT** (after both): pinch a seal, carry it to its numbered
   circle, open your fingers to drop it. Three parts, then the ending.
9. **Swipe up** in a game: move an open hand quickly from the bottom of the
   view to the top. While you pull money it is refused with a short sound.
   (`H` = test home.)
10. **Ending.** Rest a hand on PORTALS or RESTART (`H` / `R`).

Press `D` at any time to show landmarks, pinch ratio, finger count, open /
fist / pinch state and marker corners.

## Network protocol (Python and C++ must match)

- Discovery: UDP port `5010`; Python broadcasts `TWGW_DISCOVER_V1`, and the
  renderer replies with its TCP/UDP ports. The response source address is the
  laptop address; it is never treated as the phone camera address.
- Phone camera: Android IP Webcam HTTP MJPEG on port `8080` by default, found by
  scanning the laptop's directly connected IPv4 subnet.
- Camera frames: TCP port `5006`, each frame is `4-byte big-endian JPEG length`
  followed by JPEG bytes.
- Hand landmarks/confidence: UDP port `5005`, binary `H2PK` packets with two
  256-byte records, one per tracked hand (slot 1 and slot 2). Total datagram size is 520 bytes.
- Marker pose: UDP port `5007`, binary `ARUC` packets.
- Hand mask/depth: TCP port `5008`, length-prefixed `HOCC` packets.

## Troubleshooting

- **Phone stream unavailable:** confirm IP Webcam is running, both devices share a LAN, and the access point permits device-to-device traffic. For a nonstandard camera port or network isolation, use the environment overrides above.
- **Renderer not found:** start `model_viewer`, allow UDP discovery and the configured stream ports through the laptop firewall, and confirm the sender and laptop share a LAN. The normal Ubuntu workflow discovers over loopback.
- **No hands:** improve lighting, keep your hands inside the frame, and check the readout in hand debug mode (`D`).
- **Pinch not recognised / triggers too easily:** press `D` and watch the pinch ratio; the thresholds are `pinchOn` / `pinchOff` in `src/gestures.h`.
- **Swipe up not recognised:** start with the open hand low in the view and move it to the top in about half a second. Thresholds are set in `swipeParams` in `src/model_viewer.cpp` (defaults in `src/gestures.h`).
- **Two-hand tracking costs too much CPU:** `TWGW_MAX_HANDS=1 python python/phone_sender.py`.
- **Missing audio:** nothing breaks; the renderer lists every missing file at startup (`--audio-check` does the same without opening a window). Names and formats: `assets/audio/AUDIO_MANIFEST.md`.
- **Lamp appears sideways:** the GLB's local axis differs from the current default model rotation. The rotation is deliberately centralized in `model_viewer.cpp`; tune the `glm::rotate(... -12 degrees ...)` line after checking the model's actual orientation.
- **Port already in use:** stop the old sender/renderer with Ctrl+C and close any old app instances before restarting.

## Next engineering steps after this prototype works

1. Verify phone stream latency, two-hand tracking and camera orientation on the actual Android device.
2. Tune the snap, pinch, swipe and dwell thresholds and the game difficulty during live phone testing.
3. Add the audio files (see the manifest) and design the five COMING SOON wishes.
