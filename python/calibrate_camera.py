"""Calibrate the phone camera from a printed chessboard.

Run with IP Webcam streaming. Accepts either a 9x6 inner-corner grid or a board
with 9x6 squares (8x5 inner corners). Press SPACE to capture, C after 10 views
to save, or Q to quit.
"""
import time
from pathlib import Path

import cv2
import numpy as np

from camera_config import FRAME_HEIGHT, FRAME_WIDTH, discover_phone_stream

cv2.setNumThreads(2)

PATTERNS = ((9, 6), (8, 5))
DETECT_WIDTH = 640
DETECT_HEIGHT = round(DETECT_WIDTH * FRAME_HEIGHT / FRAME_WIDTH)
SQUARE_M = 0.029
OUT = Path(__file__).with_name("camera_calibration.npz")
CRITERIA = (cv2.TERM_CRITERIA_EPS + cv2.TERM_CRITERIA_MAX_ITER, 25, 0.01)


def object_points(pattern):
    points = np.zeros((pattern[0] * pattern[1], 3), np.float32)
    points[:, :2] = np.mgrid[0:pattern[0], 0:pattern[1]].T.reshape(-1, 2)
    points[:, :2] *= SQUARE_M
    return points


PHONE_STREAM_URL = discover_phone_stream()
cap = cv2.VideoCapture(PHONE_STREAM_URL)
cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
if not cap.isOpened():
    raise SystemExit(f"Could not open {PHONE_STREAM_URL}. Check IP Webcam and camera_config.py.")

obj_pts, img_pts = [], []
captured_pattern = None
notice = "Show the full chessboard; SPACE captures a detected view."
notice_until = 0.0

try:
    while True:
        ok, frame = cap.read()
        if not ok or frame is None:
            cv2.waitKey(1)
            time.sleep(0.01)
            continue

        frame = cv2.resize(frame, (FRAME_WIDTH, FRAME_HEIGHT), interpolation=cv2.INTER_AREA)
        small = cv2.resize(frame, (DETECT_WIDTH, DETECT_HEIGHT), interpolation=cv2.INTER_AREA)
        gray = cv2.cvtColor(small, cv2.COLOR_BGR2GRAY)
        view = frame.copy()
        found_pattern, corners = None, None
        flags = cv2.CALIB_CB_ADAPTIVE_THRESH | cv2.CALIB_CB_NORMALIZE_IMAGE
        for pattern in PATTERNS:
            found, detected = cv2.findChessboardCorners(gray, pattern, flags)
            if found:
                corners = cv2.cornerSubPix(gray, detected, (5, 5), (-1, -1), CRITERIA)
                corners *= FRAME_WIDTH / DETECT_WIDTH
                found_pattern = pattern
                cv2.drawChessboardCorners(view, pattern, corners, found)
                break

        if found_pattern is not None and (captured_pattern is None or captured_pattern == found_pattern):
            status = f"BOARD FOUND: {found_pattern[0]} x {found_pattern[1]} inner corners"
            status_color = (40, 230, 60)
        elif found_pattern is not None:
            status = "Board pattern changed; restart captures"
            status_color = (0, 180, 255)
        else:
            status = "NO BOARD: show every inner corner, flat and in focus"
            status_color = (40, 40, 255)

        cv2.putText(view, status, (15, 30), cv2.FONT_HERSHEY_SIMPLEX, 0.58, status_color, 2)
        cv2.putText(view, f"Captured {len(obj_pts)}/20  |  SPACE capture  C calibrate (10+)  Q quit",
                    (15, 58), cv2.FONT_HERSHEY_SIMPLEX, 0.52, (255, 255, 255), 2)
        if time.monotonic() < notice_until:
            cv2.putText(view, notice, (15, 86), cv2.FONT_HERSHEY_SIMPLEX, 0.52,
                        (0, 220, 255), 2)

        cv2.imshow("Phone camera calibration", view)
        key = cv2.waitKey(1) & 0xFF
        if key == ord("q"):
            break
        if key == ord(" "):
            if found_pattern is None:
                notice = "No board detected; adjust position, focus, and lighting."
            elif captured_pattern is not None and captured_pattern != found_pattern:
                notice = "Corner count changed; quit and restart captures."
            else:
                captured_pattern = found_pattern
                obj_pts.append(object_points(found_pattern))
                img_pts.append(corners.copy())
                notice = f"Captured view {len(obj_pts)}. Move the board before the next capture."
            notice_until = time.monotonic() + 2.5
        if key == ord("c"):
            if len(obj_pts) < 10:
                notice = f"Need at least 10 views; currently have {len(obj_pts)}."
                notice_until = time.monotonic() + 2.5
                continue
            rms, K, dist, _, _ = cv2.calibrateCamera(
                obj_pts, img_pts, (FRAME_WIDTH, FRAME_HEIGHT), None, None
            )
            np.savez(OUT, K=K, dist=dist,
                     size=np.array([FRAME_WIDTH, FRAME_HEIGHT]), rms=rms)
            print(f"Saved {OUT}\nRMS reprojection error: {rms:.2f}px\nK=\n{K}")
            break
finally:
    cap.release()
    cv2.destroyAllWindows()
