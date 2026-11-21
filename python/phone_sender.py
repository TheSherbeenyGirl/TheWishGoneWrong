"""Android phone camera + full two-hand landmark sender for The Wish Gone Wrong.

The phone supplies the camera stream through IP Webcam. This script mirrors the
frames, tracks up to two hands with MediaPipe, sends the JPEG stream to the C++
renderer over TCP 5006, and sends compact binary 21-landmark records over UDP 5005.
"""
from __future__ import annotations
from mediapipe.framework.formats import landmark_pb2
import math
import socket
import struct
import time

import cv2
import mediapipe as mp

# Keep the USB-tethered phone URL currently used by the project.
PHONE_STREAM_URL = "http://10.175.100.229:8080/video"
RENDERER_HOST = "127.0.0.1"
CAMERA_TCP_PORT = 5006
HANDS_UDP_PORT = 5005

FRAME_WIDTH = 960
FRAME_HEIGHT = 540
JPEG_QUALITY = 82
MIRROR_PREVIEW = True

PINCH_DISTANCE = 0.045
SNAP_CONTACT_DISTANCE = 0.060
SNAP_RELEASE_DISTANCE = 0.115
SNAP_MAX_GAP_SECONDS = 0.32
SNAP_COOLDOWN_SECONDS = 0.8

MAGIC = b"H2PK"
HEADER_FORMAT = "<4sI"
HAND_HEADER_FORMAT = "<BBBB"  # present, pinch, snap, reserved
LANDMARK_FORMAT = "<63f"     # 21 landmarks * (x, y, z)

mp_hands = mp.solutions.hands
mp_draw = mp.solutions.drawing_utils


class GestureMemory:
    def __init__(self) -> None:
        self.was_snap_contact = False
        self.contact_time = 0.0
        self.last_snap = 0.0


def dist2d(a, b, aspect: float) -> float:
    dx = (a.x - b.x) * aspect
    dy = a.y - b.y
    return math.hypot(dx, dy)


def encode_hand(present: bool, pinch: int = 0, snap: int = 0, landmarks=None) -> bytes:
    header = struct.pack(HAND_HEADER_FORMAT, int(present), pinch, snap, 0)
    if not present or landmarks is None:
        values = [0.0] * 63
    else:
        values = []
        for point in landmarks:
            values.extend((float(point.x), float(point.y), float(point.z)))
    return header + struct.pack(LANDMARK_FORMAT, *values)


def main() -> None:
    print("\nTHE WISH GONE WRONG — Android full-landmark sender")
    print(f"Phone stream: {PHONE_STREAM_URL}")
    print("Camera: TCP 5006 | Full hand landmarks: binary UDP 5005")
    print("Keep the phone connected through the same USB-tethering setup as before.")
    print("Press Q in the preview window or Ctrl+C to stop.\n")

    cap = cv2.VideoCapture(PHONE_STREAM_URL)
    cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
    if not cap.isOpened():
        raise RuntimeError(
            "Could not open the phone stream. Check PHONE_STREAM_URL and make "
            "sure IP Webcam is running on the phone."
        )

    hand_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    camera_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    camera_sock.settimeout(3.0)
    try:
        camera_sock.connect((RENDERER_HOST, CAMERA_TCP_PORT))
    except OSError:
        cap.release()
        hand_sock.close()
        camera_sock.close()
        raise RuntimeError(
            "Could not connect to the C++ renderer on TCP port 5006. "
            "Start ./build/model_viewer first."
        )
    camera_sock.settimeout(None)

    memories = [GestureMemory(), GestureMemory()]
    sequence = 0

    try:
        with mp_hands.Hands(
            static_image_mode=False,
            max_num_hands=2,
            model_complexity=1,
            min_detection_confidence=0.65,
            min_tracking_confidence=0.65,
        ) as hands:
            while True:
                ok, frame = cap.read()
                if not ok or frame is None:
                    time.sleep(0.02)
                    continue

                frame = cv2.resize(
                    frame, (FRAME_WIDTH, FRAME_HEIGHT), interpolation=cv2.INTER_AREA
                )
                if MIRROR_PREVIEW:
                    frame = cv2.flip(frame, 1)

                height, width = frame.shape[:2]
                results = hands.process(cv2.cvtColor(frame, cv2.COLOR_BGR2RGB))
                now = time.monotonic()
                detected = []

                if results.multi_hand_landmarks:
                    for hand_landmarks in results.multi_hand_landmarks:
                        lm = hand_landmarks.landmark
                        palm_ids = (0, 5, 9, 13, 17)
                        cx = sum(lm[i].x for i in palm_ids) / len(palm_ids)
                        cy = sum(lm[i].y for i in palm_ids) / len(palm_ids)
                        pinch_d = dist2d(lm[4], lm[8], width / height)
                        snap_d = dist2d(lm[4], lm[12], width / height)
                        detected.append({
                            "x": float(cx),
                            "y": float(cy),
                            "pinch": int(pinch_d < PINCH_DISTANCE),
                            "snap_d": snap_d,
                            "landmarks": lm,
                        })

                # Stable left-to-right slots, matching the renderer's two-hand state.
                detected.sort(key=lambda item: item["x"])
                records = []
                for slot_index in range(2):
                    if slot_index >= len(detected):
                        memories[slot_index].was_snap_contact = False
                        records.append(encode_hand(False))
                        continue

                    hand = detected[slot_index]
                    memory = memories[slot_index]
                    contact = hand["snap_d"] < SNAP_CONTACT_DISTANCE
                    snap_event = 0
                    if contact and not memory.was_snap_contact:
                        memory.contact_time = now
                    if (
                        memory.was_snap_contact
                        and not contact
                        and hand["snap_d"] > SNAP_RELEASE_DISTANCE
                        and now - memory.contact_time < SNAP_MAX_GAP_SECONDS
                        and now - memory.last_snap > SNAP_COOLDOWN_SECONDS
                    ):
                        snap_event = 1
                        memory.last_snap = now
                    memory.was_snap_contact = contact

                    records.append(encode_hand(
                        True, hand["pinch"], snap_event, hand["landmarks"]
                    ))
                    landmark_list = landmark_pb2.NormalizedLandmarkList()
                    landmark_list.landmark.extend(hand["landmarks"])

                    mp_draw.draw_landmarks(
                       frame,
                       landmark_list,
                       mp_hands.HAND_CONNECTIONS
                    ) 
                    cv2.putText(
                        frame, f"Hand {slot_index + 1}",
                        (int(hand["x"] * width) + 12, int(hand["y"] * height)),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.7, (40, 240, 90), 2,
                    )

                # Fixed-size packet: 8-byte header + 2 * (4-byte flags + 252-byte landmarks).
                packet = struct.pack(HEADER_FORMAT, MAGIC, sequence) + b"".join(records)
                hand_sock.sendto(packet, (RENDERER_HOST, HANDS_UDP_PORT))

                ok, encoded = cv2.imencode(
                    ".jpg", frame, [cv2.IMWRITE_JPEG_QUALITY, JPEG_QUALITY]
                )
                if ok:
                    payload = encoded.tobytes()
                    camera_sock.sendall(struct.pack("!I", len(payload)) + payload)

                cv2.putText(
                    frame, "ANDROID CAMERA  |  Q: quit", (18, 30),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.65, (255, 255, 255), 2,
                )
                cv2.imshow("The Wish Gone Wrong - Phone Camera / 21 Landmarks", frame)
                sequence = (sequence + 1) & 0xFFFFFFFF
                if cv2.waitKey(1) & 0xFF == ord("q"):
                    break

    except KeyboardInterrupt:
        pass
    finally:
        cap.release()
        hand_sock.close()
        camera_sock.close()
        cv2.destroyAllWindows()
        print("Android landmark sender stopped.")


if __name__ == "__main__":
    main()
