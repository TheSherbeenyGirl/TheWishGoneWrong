# The Wish Gone Wrong — Android Camera + Hand Interaction Rebuild

This is a clean interaction prototype for the existing Ubuntu / C++ OpenGL project.

## What this version implements

- Android phone camera streamed over the same Wi-Fi using the **IP Webcam** Android app.
- Python reads the phone's MJPEG stream and mirrors it for a natural selfie view.
- MediaPipe tracks up to two hands, assigns stable screen-left / screen-right slots, and detects:
  - thumb-index pinch (grab / click)
  - a thumb-middle contact followed by quick release (snap approximation)
- Video frames travel to C++ over length-prefixed TCP, avoiding oversized UDP JPEG datagrams.
- Hand/gesture data travels to C++ over UDP using one documented packet format.
- C++ displays the camera, animates smoke after a snap, loads `assets/models/lamp.glb`, lets a pinching hand move it, and uses two pinching hands to rotate / scale it.
- An open hand rubbing back-and-forth near the lamp reveals two clickable cards. Pinch a card to select it.

## Important limitations (honest)

This is a webcam-based interaction prototype, not full 6-DoF physical tracking:
- The phone camera gives 2D hand positions. The lamp can move across the image and rotate/scale, but true physical depth and perspective-accurate grasping require depth estimation / calibration.
- The snap is inferred from thumb-middle finger contact and quick release; it is not microphone-based sound detection.
- The rubbing gesture is inferred from repeated horizontal direction changes near the lamp.
- The two wish cards are placeholders for the two scene/game branches.
- The renderer uses a simple gold lighting material for the imported GLB. It does not yet preserve the original GLB PBR texture maps.

## 1. Keep your existing dependencies and lamp asset

From your existing repo, keep:
- your existing CMakeLists.txt and GLAD setup
- `assets/models/lamp.glb`

Copy this package's `src/model_viewer.cpp` over your current `src/model_viewer.cpp`.
Copy `python/phone_sender.py` and `python/requirements-phone.txt` into your repo's `python/` folder.

Do not delete your existing `build/`, `.venv/`, or asset files.

## 2. Android phone setup

1. Install **IP Webcam** on Android.
2. Connect the phone and laptop to the same Wi-Fi network.
3. Open IP Webcam and choose **Start server**.
4. The app shows a local address, for example `http://192.168.1.42:8080`.
5. Open `python/phone_sender.py` and change:
   `PHONE_STREAM_URL = "http://192.168.1.100:8080/video"`
   to your phone's actual stream URL, usually `http://PHONE_IP:8080/video`.
6. Keep the phone screen awake and leave the IP Webcam server running.

If the stream does not open, first test the URL in Firefox on the laptop. Do not guess the IP address.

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

The Python preview window should show the phone feed and both detected hands. The OpenGL window should show the same phone feed.

## 6. Interaction test

1. Show both hands to the camera.
2. Snap: touch thumb to middle finger, then quickly release. Smoke appears, then the lamp.
3. Grab: pinch thumb + index finger while your hand is over the lamp; move your hand.
4. Rotate / scale: pinch with both hands and change the angle / distance between them.
5. Rub: release the pinch, place an open hand near the lamp, and move left-right-left-right several times.
6. Click: when the two cards appear, move a hand over a card and pinch.

## Network protocol (Python and C++ must match)

- Camera: TCP port `5006`, each frame is `4-byte big-endian JPEG length + JPEG bytes`.
- Hands: UDP port `5005`.
- Packet:
  `H1|sequence|present,x,y,pinch,snap|present,x,y,pinch,snap`
- `x` and `y` are normalized camera coordinates from 0 to 1.
- Hand slots are sorted by horizontal screen position after the preview is mirrored.

## Troubleshooting

- **Phone stream unavailable:** confirm both devices are on the same Wi-Fi and open the exact stream URL in the laptop browser.
- **Black camera in C++:** start the C++ app before the Python sender; check that TCP 5006 is not occupied.
- **No hands:** increase light, keep both hands fully inside frame, and check the Python preview.
- **Snap too sensitive / not sensitive enough:** tune `SNAP_CONTACT_DISTANCE`, `SNAP_RELEASE_DISTANCE`, and `SNAP_MAX_GAP_SECONDS` in `phone_sender.py`.
- **Lamp appears sideways:** the GLB's local axis differs from the current default model rotation. The rotation is deliberately centralized in `model_viewer.cpp`; tune the `glm::rotate(... -12 degrees ...)` line after checking the model's actual orientation.
- **Port already in use:** stop the old sender/renderer with Ctrl+C and close any old app instances before restarting.

## Next engineering steps after this prototype works

1. Verify phone stream latency and camera orientation on the actual Android device.
2. Improve snap/rub gesture calibration using a short on-screen debug panel.
3. Add depth estimation / hand segmentation so the real hand can occlude the virtual lamp correctly.
4. Replace the two placeholder wish cards with actual scene branches and mini-games.
5. Add GLB PBR material support and a more realistic volumetric smoke effect.
