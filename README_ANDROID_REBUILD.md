# The Wish Gone Wrong — Android Camera + Hand Interaction Rebuild

This is an interactive AR prototype for the existing Ubuntu / C++ OpenGL project.

## What this version implements

- Android phone camera streamed over the same Wi-Fi using the **IP Webcam** Android app.
- Python reads the phone's MJPEG stream in its normal, unmirrored orientation.
- MediaPipe tracks one hand. The index fingertip drives interactions; confidence-gated landmarks use adaptive One Euro filtering.
- Video frames travel to C++ over length-prefixed TCP, avoiding oversized UDP JPEG datagrams.
- Hand/gesture data travels to C++ over UDP using one documented packet format.
- C++ displays the camera and the textured `assets/models/lamp.glb`. A finger snap makes the lamp appear on the printed ArUco marker; covering it with your hand releases smoke that fills the screen, then the two wishes appear.
- The Rich mission is a hand-touch money collection game. The Cool mission asks for one, two, then three extended fingers.

## Important limitations (honest)

This uses a phone RGB camera, not a depth camera. Hand-over-marker detection and screen-space money collisions are 2D interactions; phone and camera placement affect tracking quality. The mission backdrops are lightweight OpenGL scenes. Live phone tracking and collision quality still need to be checked with the intended phone and marker setup.

## 1. Project layout

- `src/model_viewer.cpp` – the renderer and the whole story flow
- `python/phone_sender.py` – phone video, hand tracking and marker pose
- `assets/models/lamp.glb` – the lamp
- `assets/audio/1.wav` – the audio played while the smoke covers the screen
  (not added yet; until it exists the smoke holds silently for 3 seconds)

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

The C++ source uses the same family of dependencies as your working OpenGL / Assimp viewer:
- GLAD
- GLFW
- GLM
- Assimp
- stb_image

Keep your existing CMakeLists.txt / target configuration. It should compile `src/model_viewer.cpp` into the existing `model_viewer` executable. Then:

```bash
cmake --build build --target model_viewer -j
```

If your CMake target has a different name, use that target name. If compilation fails, send the **first actual compiler error**, not the entire build log.

The model must exist here:

```text
assets/models/lamp.glb
```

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
   and the camera also watches for a thumb + middle finger pinch that springs
   open. Either one makes the lamp appear on the marker. (`Space` = test snap.)
   If snaps are missed or claps trigger it, set `TWGW_SNAP_THRESHOLD`
   (default `0.03`; lower = more sensitive). `D` shows the live mic level.
2. **Cover the lamp.** Hold your hand over the marker (the lamp) for half a
   second. Smoke pours out of the spout, fills the screen, and stays while
   `assets/audio/1.wav` plays. (`C` = test cover; `D` shows cover %.)
3. **Choose a wish.** When the smoke clears, two boxes appear:
   1. I want to be cool, 2. I want to be rich. Rest your hand on one until
   its bar fills (about 1 second). (`1` / `2` = test choice.)
4. Rich: touch the flying money with the index fingertip or nearby hand area. Collect 12 to complete the mission.
5. Cool: hold one, then two, then three fingers extended, in order. Each gesture must remain steady briefly before it advances.
6. Press `Enter` after mission completion to start again from the snap. Press `D` at any time to show landmarks, fingertip, confidence, detected gesture, marker corners, cover %, mic level, and collection status.

## Network protocol (Python and C++ must match)

- Discovery: UDP port `5010`; Python broadcasts `TWGW_DISCOVER_V1`, and the
  renderer replies with its TCP/UDP ports. The response source address is the
  laptop address; it is never treated as the phone camera address.
- Phone camera: Android IP Webcam HTTP MJPEG on port `8080` by default, found by
  scanning the laptop's directly connected IPv4 subnet.
- Camera frames: TCP port `5006`, each frame is `4-byte big-endian JPEG length`
  followed by JPEG bytes.
- Hand landmarks/confidence: UDP port `5005`, binary `H2PK` packets with two
  256-byte records (the game uses the first, one-hand record). Total datagram size is 520 bytes.
- Marker pose: UDP port `5007`, binary `ARUC` packets.
- Hand mask/depth: TCP port `5008`, length-prefixed `HOCC` packets.

## Troubleshooting

- **Phone stream unavailable:** confirm IP Webcam is running, both devices share a LAN, and the access point permits device-to-device traffic. For a nonstandard camera port or network isolation, use the environment overrides above.
- **Renderer not found:** start `model_viewer`, allow UDP discovery and the configured stream ports through the laptop firewall, and confirm the sender and laptop share a LAN. The normal Ubuntu workflow discovers over loopback.
- **No hands:** improve lighting, keep one hand and its index fingertip inside frame, and check the confidence readout in hand debug mode.
- **Covering the lamp does not start the smoke:** confirm the printed marker is ID 0 from the 4x4_50 dictionary and was seen before you covered it; press `D` and check that COVER rises above 55%.
- **Missing audio:** the renderer reports each missing WAV path at startup. The expected file is `assets/audio/1.wav` (PCM or float WAV, any sample rate).
- **Lamp appears sideways:** the GLB's local axis differs from the current default model rotation. The rotation is deliberately centralized in `model_viewer.cpp`; tune the `glm::rotate(... -12 degrees ...)` line after checking the model's actual orientation.
- **Port already in use:** stop the old sender/renderer with Ctrl+C and close any old app instances before restarting.

## Next engineering steps after this prototype works

1. Verify phone stream latency and camera orientation on the actual Android device.
2. Tune snap, cover and wish-dwell thresholds and mission difficulty during live phone testing.
3. Add depth estimation / hand segmentation so the real hand can occlude the virtual lamp correctly.
4. Replace the lightweight mission backdrops with complete wish scenes.
5. Test interaction alignment and audio playback on the target phone and laptop.
