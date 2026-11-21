import cv2
import mediapipe as mp
import socket
import math

# The camera image is intentionally NOT mirrored.
# If you ever want a selfie-style mirror, change this to True.
MIRROR_CAMERA = True
CAMERA_WIDTH = 640
CAMERA_HEIGHT = 480
JPEG_QUALITY = 85

HAND_ADDRESS = ("127.0.0.1", 5005)
CAMERA_ADDRESS = ("127.0.0.1", 5006)

hand_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
camera_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

camera = cv2.VideoCapture(0)
if not camera.isOpened():
    raise RuntimeError("Could not open camera 0")

camera.set(cv2.CAP_PROP_FRAME_WIDTH, CAMERA_WIDTH)
camera.set(cv2.CAP_PROP_FRAME_HEIGHT, CAMERA_HEIGHT)

mp_hands = mp.solutions.hands
mp_draw = mp.solutions.drawing_utils

hands = mp_hands.Hands(
    static_image_mode=False,
    max_num_hands=2,
    model_complexity=1,
    min_detection_confidence=0.7,
    min_tracking_confidence=0.7,
)

print("The Wish Gone Wrong - AR Sender")
print("Camera: normal / unmirrored" if not MIRROR_CAMERA else "Camera: mirrored")
print("Hand data -> UDP 5005 (present,x,y,pinch)")
print("Camera JPEG -> UDP 5006")
print("Pinch your thumb and index finger to reveal the lamp.")
print("Press Ctrl+C to stop.")

try:
    while True:
        ok, frame = camera.read()
        if not ok:
            continue

        frame = cv2.resize(frame, (CAMERA_WIDTH, CAMERA_HEIGHT))
        if MIRROR_CAMERA:
            frame = cv2.flip(frame, 1)

        height, width = frame.shape[:2]
        rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
        results = hands.process(rgb)

        hand_present = 0
        hand_x = 0.5
        hand_y = 0.5
        pinch_detected = 0

        if results.multi_hand_landmarks:
            # Use the first detected hand for movement; do not depend on MediaPipe's
            # Left/Right label, because that label changes with mirrored input.
            for hand_landmarks in results.multi_hand_landmarks:
                lm = hand_landmarks.landmark

                palm_ids = (0, 5, 9, 13, 17)
                hand_x = sum(lm[i].x for i in palm_ids) / len(palm_ids)
                hand_y = sum(lm[i].y for i in palm_ids) / len(palm_ids)
                hand_present = 1

                # Thumb tip = 4, index fingertip = 8.
                pinch_distance = math.hypot(
                    lm[4].x - lm[8].x,
                    lm[4].y - lm[8].y,
                )
                if pinch_distance < 0.055:
                    pinch_detected = 1

                mp_draw.draw_landmarks(
                    frame, hand_landmarks, mp_hands.HAND_CONNECTIONS
                )

                cv2.putText(
                    frame,
                    "PINCH: REVEAL" if pinch_distance < 0.055 else "HAND TRACKED",
                    (12, 30),
                    cv2.FONT_HERSHEY_SIMPLEX,
                    0.7,
                    (0, 255, 0) if pinch_distance < 0.055 else (255, 220, 0),
                    2,
                )
                # Only the first hand controls position; any detected hand may pinch.
                if hand_present:
                    break

            # Check every detected hand for the reveal pinch.
            for hand_landmarks in results.multi_hand_landmarks:
                lm = hand_landmarks.landmark
                d = math.hypot(lm[4].x - lm[8].x, lm[4].y - lm[8].y)
                if d < 0.055:
                    pinch_detected = 1
                    break

        packet = f"{hand_present},{hand_x:.5f},{hand_y:.5f},{pinch_detected}"
        hand_sock.sendto(packet.encode("ascii"), HAND_ADDRESS)

        ok, encoded = cv2.imencode(
            ".jpg", frame, [cv2.IMWRITE_JPEG_QUALITY, JPEG_QUALITY]
        )
        if ok:
            payload = encoded.tobytes()
            # A UDP datagram must remain below the practical maximum payload.
            if len(payload) <= 60000:
                camera_sock.sendto(payload, CAMERA_ADDRESS)

except KeyboardInterrupt:
    print("\nStopping AR sender...")
finally:
    hands.close()
    camera.release()
    hand_sock.close()
    camera_sock.close()
    print("Camera and sockets closed.")
