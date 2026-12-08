"""Ubuntu sender for an Android phone camera and The Wish Gone Wrong renderer.

The phone supplies the camera stream through IP Webcam. The default preview
keeps its normal left-right orientation. This script tracks up to two hands
with MediaPipe (TWGW_MAX_HANDS, default 2) and detects a printed ArUco marker,
and sends:
  * JPEG frames          -> C++ renderer, TCP 5006 (clean: no overlays)
  * 21-landmark records  -> C++ renderer, UDP 5005 (H2PK, unchanged)
  * camera intrinsics + marker pose -> C++ renderer, UDP 5007 (ARUC)

Marker detection runs on the UNMIRRORED frame (ArUco cannot read mirrored
markers); pose and hand coordinates follow the frame sent to the renderer.
"""
from __future__ import annotations
from mediapipe.framework.formats import landmark_pb2
import math
import os
import socket
import struct
import threading
import time
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import cv2
import mediapipe as mp
import numpy as np
from camera_config import FRAME_HEIGHT, FRAME_WIDTH, discover_phone_stream
from network_config import (
    AR_UDP_PORT, CAMERA_TCP_PORT, DISCOVERY_PORT, HANDS_UDP_PORT,
    OCCLUSION_TCP_PORT,
)

cv2.setNumThreads(2)

JPEG_QUALITY = 82
MIRROR_PREVIEW = False
HAND_TRACK_WIDTH = 640
HAND_TRACK_HEIGHT = 360
# MediaPipe runs on its own thread, so video frames never wait for it. With
# two hands enabled MediaPipe also runs palm detection (~13 ms) whenever fewer
# than two hands are tracked, which is why inference no longer blocks the loop.
HAND_INFERENCE_HZ = 30.0
MAX_HANDS = max(1, min(2, int(os.environ.get("TWGW_MAX_HANDS", "2"))))
SLOT_MEMORY_SECONDS = 0.5   # a slot keeps its hand identity across short dropouts

# ---- ArUco anchor ----------------------------------------------------------
MARKER_DICT = cv2.aruco.DICT_4X4_50
MARKER_ID = 0
MARKER_SIZE_M = 0.06        # side of the BLACK square as printed, in metres. MEASURE IT.
CHESSBOARD_SQUARE_M = 0.029
CHESSBOARD_PATTERNS = ((9, 6), (8, 5))  # the supported 9x6 inner-corner/square layouts
CHESSBOARD_DETECT_WIDTH = 640
HAND_PALM_WIDTH_M = 0.085   # initial metric scale; tune to your palm if needed
MAX_REPROJ_PX = 7.0         # reject poses that do not fit the detected corners
POSE_HOLD_SECONDS = 0.35    # bridge brief partial occlusions / detector misses
FALLBACK_HFOV_DEG = 65.0    # used only until you run calibrate_camera.py ([ and ] adjust)
CALIBRATION_FILE = Path(__file__).with_name("camera_calibration.npz")

MAGIC = b"H2PK"
HEADER_FORMAT = "<4sI"
HAND_HEADER_FORMAT = "<BBBB"  # present, reserved, reserved, confidence (0..255)
LANDMARK_FORMAT = "<63f"     # 21 landmarks * (x, y, z)

# ARUC packet: magic, seq, valid, [W,H,fx,fy,cx,cy,marker-size], R, t,
# then the four detected marker corners as normalized x/y pairs. Older
# 84/88-byte packets remain accepted by the C++ receiver.
AR_MAGIC = b"ARUC"
AR_FORMAT = "<4sII7f9f3f8f"
OCCLUSION_HEADER_FORMAT = "<4sIHHffI"

mp_hands = mp.solutions.hands
mp_draw = mp.solutions.drawing_utils

_h = MARKER_SIZE_M / 2.0
# Corner order of cv2.aruco: top-left, top-right, bottom-right, bottom-left.
MARKER_OBJ_POINTS = np.array(
    [[-_h, _h, 0], [_h, _h, 0], [_h, -_h, 0], [-_h, -_h, 0]], dtype=np.float32
)


class HandSlotAssigner:
    """Give each tracked hand a stable packet slot (0 or 1).

    MediaPipe's output order can change from frame to frame. Slots are matched
    to the nearest previous palm position, so a hand keeps its slot while it
    moves and the renderer's filters and drags never jump between hands. A lone
    new hand always starts in slot 0.
    """

    def __init__(self):
        self.last = [None, None]       # last palm centre (x, y) per slot
        self.last_seen = [0.0, 0.0]

    @staticmethod
    def _distance(hand, point):
        return math.hypot(hand["x"] - point[0], hand["y"] - point[1])

    def assign(self, detections, now):
        active = [self.last[i] is not None and now - self.last_seen[i] < SLOT_MEMORY_SECONDS
                  for i in range(2)]
        slots = [None, None]
        if len(detections) >= 2:
            a, b = detections[0], detections[1]

            def cost(hand, slot):
                return self._distance(hand, self.last[slot]) if active[slot] else 0.25

            if cost(a, 0) + cost(b, 1) <= cost(a, 1) + cost(b, 0):
                slots = [a, b]
            else:
                slots = [b, a]
        elif len(detections) == 1:
            hand = detections[0]
            if active[1] and (not active[0] or
                              self._distance(hand, self.last[1]) < self._distance(hand, self.last[0])):
                slots[1] = hand
            else:
                slots[0] = hand
        for i, hand in enumerate(slots):
            if hand is not None:
                self.last[i] = (hand["x"], hand["y"])
                self.last_seen[i] = now
        return slots


class HandInferenceWorker:
    """Runs MediaPipe Hands on the newest submitted frame on a worker thread."""

    def __init__(self, max_hands: int):
        self.max_hands = max_hands
        self.condition = threading.Condition()
        self.pending = None
        self.results = None
        self.result_time = 0.0
        self.busy = False
        self.stopped = False
        self.error = None
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def submit(self, frame_bgr):
        with self.condition:
            self.pending = frame_bgr
            self.condition.notify()

    def idle(self) -> bool:
        with self.condition:
            return not self.busy and self.pending is None

    def latest(self):
        with self.condition:
            if self.error is not None:
                raise RuntimeError("hand tracking stopped") from self.error
            return self.results

    def _run(self):
        try:
            with mp_hands.Hands(
                static_image_mode=False,
                max_num_hands=self.max_hands,
                model_complexity=0,
                min_detection_confidence=0.60,
                min_tracking_confidence=0.60,
            ) as hands:
                while True:
                    with self.condition:
                        self.condition.wait_for(lambda: self.pending is not None or self.stopped)
                        if self.stopped:
                            return
                        frame, self.pending = self.pending, None
                        self.busy = True
                    rgb = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
                    results = hands.process(rgb)
                    with self.condition:
                        self.results = results
                        self.result_time = time.monotonic()
                        self.busy = False
        except Exception as error:  # surfaced to the main loop by latest()
            with self.condition:
                self.error = error
                self.busy = False

    def stop(self):
        with self.condition:
            self.stopped = True
            self.condition.notify_all()
        self.thread.join(timeout=3.0)


def dist2d(a, b, aspect: float) -> float:
    dx = (a.x - b.x) * aspect
    dy = a.y - b.y
    return math.hypot(dx, dy)


def encode_hand(present: bool, landmarks=None, confidence: float = 0.0) -> bytes:
    confidence_byte = int(np.clip(round(confidence * 255.0), 0, 255)) if present else 0
    header = struct.pack(HAND_HEADER_FORMAT, int(present), 0, 0, confidence_byte)
    if not present or landmarks is None:
        values = [0.0] * 63
    else:
        values = []
        for point in landmarks:
            values.extend((float(point.x), float(point.y), float(point.z)))
    return header + struct.pack(LANDMARK_FORMAT, *values)


# ---- camera model ----------------------------------------------------------
def guess_camera_matrix(hfov_deg: float) -> np.ndarray:
    fx = (FRAME_WIDTH / 2.0) / math.tan(math.radians(hfov_deg) / 2.0)
    return np.array(
        [[fx, 0, FRAME_WIDTH / 2.0], [0, fx, FRAME_HEIGHT / 2.0], [0, 0, 1]],
        dtype=np.float64,
    )


def load_calibration():
    """Return (K, undistort_maps or None, calibrated)."""
    if CALIBRATION_FILE.exists():
        data = np.load(CALIBRATION_FILE)
        size = tuple(int(v) for v in data["size"])
        if size == (FRAME_WIDTH, FRAME_HEIGHT):
            K, dist = data["K"], data["dist"]
            maps = cv2.initUndistortRectifyMap(
                K, dist, None, K, (FRAME_WIDTH, FRAME_HEIGHT), cv2.CV_16SC2
            )
            print(f"Loaded camera calibration (RMS {float(data['rms']):.2f}px).")
            return K, maps, True
        print("Calibration file is for a different frame size; ignoring it.")
    print(f"No calibration: guessing {FALLBACK_HFOV_DEG:.0f} deg HFOV. "
          "Run python/calibrate_camera.py for accurate depth.")
    return guess_camera_matrix(FALLBACK_HFOV_DEG), None, False


def estimate_marker_pose(frame_bgr, detector, K):
    """Pose of the marker in the UNMIRRORED camera frame: (R, t, corners) or None."""
    gray = cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2GRAY)
    corners, ids, _ = detector.detectMarkers(gray)
    if ids is None:
        return None
    zero = np.zeros(5)
    for c, marker_id in zip(corners, ids.flatten()):
        if int(marker_id) != MARKER_ID:
            continue
        pts = c.reshape(4, 2).astype(np.float32)
        ok, rvec, tvec = cv2.solvePnP(
            MARKER_OBJ_POINTS, pts, K, zero, flags=cv2.SOLVEPNP_IPPE_SQUARE
        )
        if not ok:
            continue
        proj, _ = cv2.projectPoints(MARKER_OBJ_POINTS, rvec, tvec, K, zero)
        err = float(np.linalg.norm(proj.reshape(4, 2) - pts, axis=1).mean())
        if err > MAX_REPROJ_PX:
            continue
        R, _ = cv2.Rodrigues(rvec)
        return R, tvec.reshape(3), pts
    return None


def _transform(R, t):
    T = np.eye(4, dtype=np.float64)
    T[:3, :3] = R
    T[:3, 3] = np.asarray(t, dtype=np.float64).reshape(3)
    return T


def _pose_from_transform(T):
    return T[:3, :3].copy(), T[:3, 3].copy()


def estimate_chessboard_pose(frame_bgr, K, pattern=None, previous=None):
    """Track the printed calibration board; returns pose, locked pattern, corners."""
    gray = cv2.cvtColor(frame_bgr, cv2.COLOR_BGR2GRAY)
    scale = CHESSBOARD_DETECT_WIDTH / float(gray.shape[1])
    small = cv2.resize(gray, (CHESSBOARD_DETECT_WIDTH,
        round(gray.shape[0] * scale)), interpolation=cv2.INTER_AREA)
    patterns = (pattern,) if pattern is not None else CHESSBOARD_PATTERNS
    flags = cv2.CALIB_CB_ADAPTIVE_THRESH | cv2.CALIB_CB_NORMALIZE_IMAGE
    criteria = (cv2.TERM_CRITERIA_EPS + cv2.TERM_CRITERIA_MAX_ITER, 25, 0.01)
    zero = np.zeros(5)
    candidates = []
    for candidate_pattern in patterns:
        found, corners = cv2.findChessboardCorners(small, candidate_pattern, flags)
        if not found:
            continue
        corners = cv2.cornerSubPix(small, corners, (5, 5), (-1, -1), criteria)
        corners = corners / scale
        cols, rows = candidate_pattern
        obj = np.zeros((cols * rows, 3), dtype=np.float32)
        obj[:, :2] = np.mgrid[0:cols, 0:rows].T.reshape(-1, 2) * CHESSBOARD_SQUARE_M
        # The corner order can reverse when a symmetric board turns. Try both
        # orders and keep the pose closest to the previous board pose.
        for image_points in (corners, corners[::-1].copy()):
            ok, rvec, tvec = cv2.solvePnP(
                obj, image_points, K, zero, flags=cv2.SOLVEPNP_ITERATIVE
            )
            if not ok or tvec[2, 0] <= 0:
                continue
            projected, _ = cv2.projectPoints(obj, rvec, tvec, K, zero)
            error = float(np.linalg.norm(projected.reshape(-1, 2) -
                image_points.reshape(-1, 2), axis=1).mean())
            if error > 5.5:
                continue
            R, _ = cv2.Rodrigues(rvec)
            T = _transform(R, tvec)
            continuity = 0.0
            if previous is not None:
                dR = T[:3, :3] @ previous[:3, :3].T
                delta, _ = cv2.Rodrigues(dR)
                continuity = float(np.linalg.norm(T[:3, 3] - previous[:3, 3]) +
                    0.15 * np.linalg.norm(delta))
            candidates.append((continuity + error * 0.002, T, candidate_pattern,
                               corners.reshape(-1, 2)))
    if not candidates:
        return None, pattern, None
    _, T, chosen_pattern, corners = min(candidates, key=lambda value: value[0])
    return _pose_from_transform(T), chosen_pattern, corners


def update_board_marker_transform(T_board_marker, candidate):
    """Reject jumps and gently filter the fixed chessboard-to-marker transform."""
    if T_board_marker is None:
        return candidate
    delta = candidate[:3, :3] @ T_board_marker[:3, :3].T
    angle_vec, _ = cv2.Rodrigues(delta)
    if (np.linalg.norm(candidate[:3, 3] - T_board_marker[:3, 3]) > 0.12 or
            np.linalg.norm(angle_vec) > math.radians(35)):
        return T_board_marker
    alpha = 0.12
    step, _ = cv2.Rodrigues(alpha * angle_vec)
    result = np.eye(4, dtype=np.float64)
    result[:3, :3] = step @ T_board_marker[:3, :3]
    result[:3, 3] = (1.0 - alpha) * T_board_marker[:3, 3] + alpha * candidate[:3, 3]
    return result


def encode_ar(sequence: int, pose, K, mirrored: bool, source: int = 1) -> bytes:
    cx = (FRAME_WIDTH - K[0, 2]) if mirrored else K[0, 2]
    intr = (float(FRAME_WIDTH), float(FRAME_HEIGHT), float(K[0, 0]),
            float(K[1, 1]), float(cx), float(K[1, 2]), float(MARKER_SIZE_M))
    if pose is None:
        R, t, valid = np.eye(3), np.zeros(3), 0
        corners = np.zeros((4, 2), dtype=np.float32)
    else:
        R, t, valid = pose[0], pose[1], source
        if len(pose) > 2 and pose[2] is not None:
            corners = np.asarray(pose[2], dtype=np.float32).reshape(4, 2).copy()
        else:
            # Board-propagated poses do not have a detector quadrilateral, so
            # project the configured physical marker plane using the same pose.
            rvec, _ = cv2.Rodrigues(np.asarray(R, dtype=np.float64))
            corners, _ = cv2.projectPoints(
                MARKER_OBJ_POINTS, rvec, np.asarray(t, dtype=np.float64).reshape(3),
                K, np.zeros(5)
            )
            corners = corners.reshape(4, 2).astype(np.float32)
        if mirrored:
            corners[:, 0] = FRAME_WIDTH - corners[:, 0]
        corners[:, 0] /= float(FRAME_WIDTH)
        corners[:, 1] /= float(FRAME_HEIGHT)
    return struct.pack(AR_FORMAT, AR_MAGIC, sequence, valid, *intr,
                       *[float(v) for v in R.reshape(9)], *[float(v) for v in t],
                       *[float(v) for v in corners.reshape(8)])


def discover_renderer():
    """Ask the laptop renderer for its reachable address and receiver ports."""
    override = os.environ.get("TWGW_RENDERER_HOST")
    if override:
        return override, CAMERA_TCP_PORT, HANDS_UDP_PORT, AR_UDP_PORT, OCCLUSION_TCP_PORT

    request = b"TWGW_DISCOVER_V1"
    discovery = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    discovery.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    discovery.settimeout(0.35)
    try:
        destinations = {("127.0.0.1", DISCOVERY_PORT),
                        ("255.255.255.255", DISCOVERY_PORT)}
        try:
            from camera_config import _local_ipv4_networks
            for network, _ in _local_ipv4_networks():
                destinations.add((str(network.broadcast_address), DISCOVERY_PORT))
        except OSError:
            pass
        for destination in destinations:
            try:
                discovery.sendto(request, destination)
            except OSError:
                continue
        deadline = time.monotonic() + 1.2
        while time.monotonic() < deadline:
            try:
                packet, peer = discovery.recvfrom(256)
            except socket.timeout:
                break
            fields = packet.decode("ascii", errors="ignore").split()
            if len(fields) != 5 or fields[0] != "TWGW_SERVER_V1":
                continue
            camera, hands, marker, occlusion = map(int, fields[1:])
            return peer[0], camera, hands, marker, occlusion
    finally:
        discovery.close()
    raise OSError(
        f"renderer discovery timed out on UDP {DISCOVERY_PORT}; "
        "start model_viewer and check that both devices share a network"
    )


def connect_renderer_channels():
    """Negotiate the laptop address and open both reliable TCP streams."""
    while True:
        camera_sock = occlusion_sock = None
        try:
            host, camera_port, hands_port, marker_port, occlusion_port = discover_renderer()
            camera_sock = socket.create_connection((host, camera_port), timeout=3.0)
            occlusion_sock = socket.create_connection((host, occlusion_port), timeout=3.0)
            camera_sock.settimeout(3.0)
            occlusion_sock.settimeout(3.0)
            print(f"[network] renderer laptop found at {host}; TCP camera {camera_port}, "
                  f"TCP occlusion {occlusion_port}, UDP hands {hands_port}, "
                  f"UDP marker {marker_port}", flush=True)
            return host, camera_sock, occlusion_sock, hands_port, marker_port
        except (OSError, ValueError) as error:
            if camera_sock:
                camera_sock.close()
            if occlusion_sock:
                occlusion_sock.close()
            print(f"[network] renderer unavailable ({error}); retrying in 2 seconds",
                  flush=True)
            time.sleep(2.0)


class LatestFrameCapture:
    """Continuously drain the camera and hand processing the newest frame only."""
    def __init__(self, capture):
        self.capture = capture
        self.condition = threading.Condition()
        self.latest_frame = None
        self.latest_sequence = 0
        self.delivered_sequence = 0
        self.stopped = False
        self.read_failures = 0
        self.started_at = time.monotonic()
        self.last_frame_at = 0.0
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _read_loop(self):
        while not self.stopped:
            ok, frame = self.capture.read()
            with self.condition:
                if ok and frame is not None:
                    self.latest_frame = frame
                    self.latest_sequence += 1
                    self.read_failures = 0
                    self.last_frame_at = time.monotonic()
                else:
                    self.read_failures += 1
                self.condition.notify_all()
            if not ok:
                time.sleep(0.01)

    def read(self):
        with self.condition:
            self.condition.wait_for(
                lambda: self.latest_sequence > self.delivered_sequence or self.stopped,
                timeout=0.5,
            )
            if self.latest_sequence > self.delivered_sequence:
                self.delivered_sequence = self.latest_sequence
                return True, self.latest_frame.copy()
            return False, None

    def set(self, prop, value):
        return self.capture.set(prop, value)

    def isOpened(self):
        return self.capture.isOpened()

    def stalled(self):
        with self.condition:
            reference = self.last_frame_at or self.started_at
            grace = 6.0 if self.last_frame_at else 8.0
            return time.monotonic() - reference > grace

    def release(self):
        with self.condition:
            self.stopped = True
            self.condition.notify_all()
        self.reader.join(timeout=3.0)
        if self.reader.is_alive():
            raise RuntimeError("Camera reader did not stop before its timeout")
        self.capture.release()


def open_phone_stream():
    """Discover/reopen the Android camera stream with retry instead of exiting."""
    while True:
        cap = None
        try:
            url = discover_phone_stream()
            try:
                cap = cv2.VideoCapture(
                    url, cv2.CAP_FFMPEG,
                    [cv2.CAP_PROP_OPEN_TIMEOUT_MSEC, 4000,
                     cv2.CAP_PROP_READ_TIMEOUT_MSEC, 3000],
                )
            except (TypeError, cv2.error):
                cap = cv2.VideoCapture(url)
            cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)
            if cap.isOpened():
                print(f"[network] Android phone stream connected: {url}", flush=True)
                return LatestFrameCapture(cap), url
            raise OSError(f"camera stream did not open at {url}")
        except (OSError, RuntimeError) as error:
            if cap is not None:
                cap.release()
            print(f"[network] phone camera unavailable ({error}); retrying in 2 seconds",
                  flush=True)
            time.sleep(2.0)


def mirror_pose(R, t):
    """Pose in the horizontally flipped image (proper rotation: F R F, F t)."""
    F = np.diag([-1.0, 1.0, 1.0])
    return F @ R @ F, F @ t


def make_hand_support(landmarks, width: int, height: int) -> np.ndarray:
    """Fast landmark silhouette used to restrict person segmentation to hands."""
    points = np.array(
        [[int(np.clip(p.x * width, 0, width - 1)),
          int(np.clip(p.y * height, 0, height - 1))] for p in landmarks],
        dtype=np.int32,
    )
    palm_width = max(10, int(np.linalg.norm(points[5] - points[17])))
    mask = np.zeros((height, width), dtype=np.uint8)
    palm = cv2.convexHull(points[[0, 1, 5, 9, 13, 17]])
    cv2.fillConvexPoly(mask, palm, 255)

    finger_chains = ((0, 1, 2, 3, 4), (0, 5, 6, 7, 8),
                     (0, 9, 10, 11, 12), (0, 13, 14, 15, 16),
                     (0, 17, 18, 19, 20))
    for chain_index, chain in enumerate(finger_chains):
        scale = 0.22 if chain_index == 0 else 0.19
        thickness = max(3, int(palm_width * scale))
        for a, b in zip(chain, chain[1:]):
            cv2.line(mask, tuple(points[a]), tuple(points[b]), 255, thickness, cv2.LINE_AA)
        for index in chain[1:]:
            cv2.circle(mask, tuple(points[index]), max(2, thickness // 2), 255, -1, cv2.LINE_AA)

    return cv2.morphologyEx(mask, cv2.MORPH_CLOSE,
        cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3)))


def estimate_hand_depth(landmarks, K, width: int, height: int, world_landmarks=None) -> float:
    """Estimate camera-forward depth, correcting palm foreshortening when possible."""
    p5 = np.array([landmarks[5].x * width, landmarks[5].y * height])
    p17 = np.array([landmarks[17].x * width, landmarks[17].y * height])
    palm_pixels = max(float(np.linalg.norm(p5 - p17)), 12.0)
    projected_palm_m = HAND_PALM_WIDTH_M
    if world_landmarks is not None:
        a, b = world_landmarks[5], world_landmarks[17]
        vector = np.array([a.x-b.x, a.y-b.y, a.z-b.z], dtype=np.float64)
        full_span = float(np.linalg.norm(vector))
        camera_plane_span = float(np.linalg.norm(vector[:2]))
        if full_span > 1e-4:
            projected_palm_m *= camera_plane_span / full_span
    depth = float(K[0, 0]) * projected_palm_m / palm_pixels
    if world_landmarks is not None:
        # MediaPipe world z is wrist-relative in metres; use the palm's relative
        # depth to move the palm estimate from the wrist plane to the hand plane.
        relative_z_m = float(np.median([
            world_landmarks[i].z - world_landmarks[0].z for i in (5, 9, 13, 17)
        ]))
        depth += relative_z_m
    else:
        relative_z = float(np.median([landmarks[i].z for i in (0, 5, 9, 13, 17)]))
        depth += relative_z * width * depth / float(K[0, 0])
    return float(np.clip(depth, 0.12, 5.0))


def main() -> None:
    print("\nTHE WISH GONE WRONG — Ubuntu sender (Android camera + hand tracking)")
    print("Discovering the Android camera and renderer laptop automatically.")
    print("Press Q in the preview window or Ctrl+C to stop.\n")

    K, undistort_maps, calibrated = load_calibration()
    hfov = FALLBACK_HFOV_DEG
    detector_params = cv2.aruco.DetectorParameters()
    detector_params.cornerRefinementMethod = cv2.aruco.CORNER_REFINE_SUBPIX
    detector = cv2.aruco.ArucoDetector(
        cv2.aruco.getPredefinedDictionary(MARKER_DICT), detector_params
    )

    cap, phone_stream_url = open_phone_stream()
    hand_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    renderer_host, camera_sock, occlusion_sock, hands_port, marker_port = \
        connect_renderer_channels()

    def reconnect_renderer():
        nonlocal renderer_host, camera_sock, occlusion_sock, hands_port, marker_port
        camera_sock.close()
        occlusion_sock.close()
        renderer_host, camera_sock, occlusion_sock, hands_port, marker_port = \
            connect_renderer_channels()

    sequence = 0
    last_marker_pose = None
    last_marker_time = 0.0
    board_pattern = None
    previous_board_transform = None
    board_to_marker = None
    last_board_pose = None
    last_board_corners = None
    last_board_pose_time = 0.0
    # The chessboard search takes 15 ms when a board is visible but 120-160 ms
    # when there is none, so it runs on its own thread and never holds up the
    # video. When it keeps failing it backs off to about once a second.
    board_executor = ThreadPoolExecutor(max_workers=1)
    board_job = None          # (future, marker pose of the same frame, frame time)
    board_misses = 0
    next_board_try = 0.0
    depth_histories = [deque(maxlen=5), deque(maxlen=5)]
    smoothed_hand_depths = [None, None]
    last_depth_seen = [0.0, 0.0]
    last_diagnostic_time = 0.0
    last_hand_submit_time = 0.0
    slot_assigner = HandSlotAssigner()
    hand_worker = HandInferenceWorker(MAX_HANDS)
    print(f"Tracking up to {MAX_HANDS} hand(s) (TWGW_MAX_HANDS).")
    empty_labels = np.zeros((FRAME_HEIGHT, FRAME_WIDTH), dtype=np.uint8)
    empty_mask_ok, empty_mask_encoded = cv2.imencode(
        ".png", empty_labels, [cv2.IMWRITE_PNG_COMPRESSION, 1]
    )
    if not empty_mask_ok:
        raise RuntimeError("Could not initialize the empty hand mask")
    empty_mask_bytes = empty_mask_encoded.tobytes()

    try:
        while True:
            ok, frame = cap.read()
            if not ok or frame is None:
                if cap.stalled():
                    print("[network] phone stream stopped; rediscovering Android camera",
                          flush=True)
                    cap.release()
                    cap, phone_stream_url = open_phone_stream()
                else:
                    time.sleep(0.02)
                continue

            frame = cv2.resize(
                frame, (FRAME_WIDTH, FRAME_HEIGHT), interpolation=cv2.INTER_AREA
            )
            if undistort_maps is not None:
                frame = cv2.remap(frame, undistort_maps[0], undistort_maps[1],
                                  cv2.INTER_LINEAR)

            now = time.monotonic()
            # ArUco detection stays full-rate on this thread.
            marker_pose_raw = estimate_marker_pose(frame, detector, K)
            want_board = (
                (marker_pose_raw is not None and board_to_marker is None) or
                (marker_pose_raw is None and board_to_marker is not None)
            )
            board_pose_raw = None
            board_corners = None
            linked_marker_pose = None   # marker pose from the board result's frame
            if board_job is not None and board_job[0].done():
                future, job_marker_pose, job_time = board_job
                board_job = None
                result_pose, board_pattern, result_corners = future.result()
                if result_pose is not None:
                    board_misses = 0
                    board_pose_raw, board_corners = result_pose, result_corners
                    last_board_pose, last_board_corners = result_pose, result_corners
                    last_board_pose_time = job_time
                    linked_marker_pose = job_marker_pose
                else:
                    board_misses += 1
                    next_board_try = now + min(1.0, 0.1 * board_misses)
            if want_board and board_job is None and now >= next_board_try:
                board_job = (board_executor.submit(
                    estimate_chessboard_pose, frame.copy(), K, board_pattern,
                    previous_board_transform), marker_pose_raw, now)
            if (board_pose_raw is None and board_to_marker is not None and
                    marker_pose_raw is None and last_board_pose is not None and
                    now - last_board_pose_time < 0.25):
                board_pose_raw = last_board_pose
                board_corners = last_board_corners
            board_transform = None
            if board_pose_raw is not None:
                board_transform = _transform(*board_pose_raw)
                previous_board_transform = board_transform

            # Learn the board->marker link only from a board pose and a
            # marker pose that came from the same camera frame.
            if linked_marker_pose is not None and board_transform is not None:
                candidate = np.linalg.inv(board_transform) @ _transform(
                    linked_marker_pose[0], linked_marker_pose[1]
                )
                board_to_marker = update_board_marker_transform(
                    board_to_marker, candidate
                )

            if marker_pose_raw is not None:
                pose = marker_pose_raw
                pose_source = 1  # directly detected ArUco
                last_marker_pose = pose
                last_marker_time = now
            elif board_transform is not None and board_to_marker is not None:
                camera_marker = board_transform @ board_to_marker
                pose = _pose_from_transform(camera_marker)
                pose_source = 2  # pose propagated from the fixed chessboard
                last_marker_pose = pose
                last_marker_time = now
            elif last_marker_pose is not None and now - last_marker_time < POSE_HOLD_SECONDS:
                pose = last_marker_pose
                pose_source = 3  # short hold while either reference reacquires
            else:
                pose = None
                pose_source = 0

            if MIRROR_PREVIEW:
                frame = cv2.flip(frame, 1)
                if pose is not None:
                    mirrored_R, mirrored_t = mirror_pose(pose[0], pose[1])
                    pose = (mirrored_R, mirrored_t, pose[2] if len(pose) > 2 else None)
            clean_frame = frame.copy()   # what the renderer receives (no overlays)

            height, width = frame.shape[:2]
            # MediaPipe only needs normalized landmarks. It runs on a smaller
            # copy on its own thread; this loop never waits for it, so video
            # and networking stay full-rate. The newest result is reused.
            if (now - last_hand_submit_time >= 1.0 / HAND_INFERENCE_HZ and
                    hand_worker.idle()):
                hand_worker.submit(cv2.resize(
                    frame, (HAND_TRACK_WIDTH, HAND_TRACK_HEIGHT),
                    interpolation=cv2.INTER_AREA,
                ))
                last_hand_submit_time = now
            results = hand_worker.latest()
            detected = []

            if results is not None and results.multi_hand_landmarks:
                world_hands = results.multi_hand_world_landmarks or []
                for hand_index, hand_landmarks in enumerate(results.multi_hand_landmarks):
                    lm = hand_landmarks.landmark
                    palm_ids = (0, 5, 9, 13, 17)
                    cx = sum(lm[i].x for i in palm_ids) / len(palm_ids)
                    cy = sum(lm[i].y for i in palm_ids) / len(palm_ids)
                    aspect = width / height
                    palm_width = max(dist2d(lm[5], lm[17], aspect), 1e-4)
                    hand_score = 0.0
                    if results.multi_handedness and hand_index < len(results.multi_handedness):
                        classifications = results.multi_handedness[hand_index].classification
                        if classifications:
                            hand_score = float(classifications[0].score)
                    if hand_score < 0.55:
                        continue
                    detected.append({
                        "x": float(cx),
                        "y": float(cy),
                        "landmarks": lm,
                        "confidence": hand_score,
                        "world_landmarks": (world_hands[hand_index].landmark
                            if hand_index < len(world_hands) else None),
                    })

            # Stable slots prevent identity changes during quick motion.
            slot_hands = slot_assigner.assign(detected, now)
            records = []
            for slot_index in range(2):
                hand = slot_hands[slot_index]
                if hand is None:
                    records.append(encode_hand(False))
                    continue

                records.append(encode_hand(
                    True, hand["landmarks"], hand["confidence"]
                ))
                landmark_list = landmark_pb2.NormalizedLandmarkList()
                landmark_list.landmark.extend(hand["landmarks"])

                mp_draw.draw_landmarks(
                   frame,
                   landmark_list,
                   mp_hands.HAND_CONNECTIONS
                )
                cursor = (int(hand["x"] * width), int(hand["y"] * height))
                cursor_color = (40, 245, 100)
                cv2.circle(frame, cursor, 14, cursor_color, 2, cv2.LINE_AA)
                cv2.drawMarker(frame, cursor, cursor_color, cv2.MARKER_CROSS,
                               24, 2, cv2.LINE_AA)
                cv2.putText(
                    frame, f"INDEX {hand['confidence']:.2f}",
                    (cursor[0] + 16, cursor[1] - 10),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.6, cursor_color, 2,
                )

            # Build a stable hand-only silhouette directly from MediaPipe's
            # 21 landmarks. This avoids selfie segmentation flicker and the
            # latency of an extra full-frame segmentation model.
            labels = np.zeros((height, width), dtype=np.uint8)
            depths = [10.0, 10.0]
            for slot_index, hand in enumerate(slot_hands):
                if hand is None:
                    if now - last_depth_seen[slot_index] > 0.7:
                        depth_histories[slot_index].clear()
                        smoothed_hand_depths[slot_index] = None
                    continue
                support = make_hand_support(hand["landmarks"], width, height)
                if now - last_depth_seen[slot_index] > 0.7:
                    depth_histories[slot_index].clear()
                    smoothed_hand_depths[slot_index] = None
                raw_depth = estimate_hand_depth(hand["landmarks"], K, width, height,
                                                hand["world_landmarks"])
                depth_histories[slot_index].append(raw_depth)
                robust_depth = float(np.median(depth_histories[slot_index]))
                old_depth = smoothed_hand_depths[slot_index]
                if old_depth is None:
                    depth = robust_depth
                else:
                    jump_limited = old_depth + float(np.clip(robust_depth-old_depth,
                                                             -0.06, 0.06))
                    depth = old_depth + 0.28 * (jump_limited-old_depth)
                smoothed_hand_depths[slot_index] = depth
                last_depth_seen[slot_index] = now
                depths[slot_index] = depth
                pixels = support > 0
                if slot_index == 0:
                    labels[pixels] = 127
                else:
                    # At overlapping pixels use the nearer hand's depth.
                    nearer = depth < depths[0]
                    labels[pixels & ((labels == 0) | nearer)] = 254
            if any(hand is not None for hand in slot_hands):
                ok_mask, encoded_mask = cv2.imencode(
                    ".png", labels, [cv2.IMWRITE_PNG_COMPRESSION, 1]
                )
                mask_bytes = encoded_mask.tobytes() if ok_mask else b""
            else:
                ok_mask, mask_bytes = True, empty_mask_bytes
            if ok_mask:
                occ_header = struct.pack(
                    OCCLUSION_HEADER_FORMAT, b"HOCC", sequence,
                    width, height, depths[0], depths[1], len(mask_bytes)
                )
                occ_packet = occ_header + mask_bytes
                try:
                    occlusion_sock.sendall(struct.pack("!I", len(occ_packet)) + occ_packet)
                except OSError as error:
                    print(f"[network] occlusion stream dropped ({error}); reconnecting",
                          flush=True)
                    reconnect_renderer()

            # Local preview diagnostics: tint the exact hand mask sent to C++.
            active_mask = labels > 0
            if np.any(active_mask):
                tint = np.zeros_like(frame)
                tint[labels == 127] = (255, 80, 20)
                tint[labels == 254] = (30, 220, 255)
                frame[active_mask] = cv2.addWeighted(
                    frame[active_mask], 0.45, tint[active_mask], 0.55, 0
                )
            mask_pixels = int(np.count_nonzero(active_mask))
            depth_text = " ".join(f"{depths[i]:.2f}m" for i, hand in enumerate(slot_hands)
                                   if hand is not None)
            if now - last_diagnostic_time >= 1.0:
                print("[tracking]", pose_source, "hands", len(detected), "mask", mask_pixels, "depth", depth_text, flush=True)
                last_diagnostic_time = now
            cv2.putText(frame, f"HAND MASK {mask_pixels}px  DEPTH {depth_text or '--'}",
                        (18, 90), cv2.FONT_HERSHEY_SIMPLEX, 0.55, (255, 255, 255), 2)

            # Fixed-size packet: 8-byte header + 2 * (4-byte flags + 252-byte landmarks).
            packet = struct.pack(HEADER_FORMAT, MAGIC, sequence) + b"".join(records)
            try:
                hand_sock.sendto(packet, (renderer_host, hands_port))
                hand_sock.sendto(
                    encode_ar(sequence, pose, K, MIRROR_PREVIEW, pose_source),
                    (renderer_host, marker_port),
                )
            except OSError as error:
                print(f"[network] hand packet send failed ({error}); rediscovering laptop",
                      flush=True)
                reconnect_renderer()

            ok, encoded = cv2.imencode(
                ".jpg", clean_frame, [cv2.IMWRITE_JPEG_QUALITY, JPEG_QUALITY]
            )
            if ok:
                payload = encoded.tobytes()
                try:
                    camera_sock.sendall(struct.pack("!I", len(payload)) + payload)
                except OSError as error:
                    print(f"[network] camera stream dropped ({error}); reconnecting",
                          flush=True)
                    reconnect_renderer()

            # Preview-only overlays.
            if pose_source == 1:
                K_view = K.copy()
                if MIRROR_PREVIEW:
                    K_view[0, 2] = FRAME_WIDTH - K[0, 2]
                rvec, _ = cv2.Rodrigues(pose[0])
                cv2.drawFrameAxes(frame, K_view, np.zeros(5), rvec,
                                  pose[1].reshape(3, 1), MARKER_SIZE_M * 0.7)
                status = (f"MARKER + BOARD LINKED  {np.linalg.norm(pose[1]) * 100:.0f} cm"
                          if board_to_marker is not None else
                          f"MARKER TRACKED — show board too  {np.linalg.norm(pose[1]) * 100:.0f} cm")
                color = (40, 240, 90)
            elif pose_source == 2:
                status = "BOARD TRACKING — ArUco hidden"
                color = (0, 220, 255)
            elif pose_source == 3:
                status = "POSE HOLD — waiting for marker/board"
                color = (0, 160, 255)
            elif board_pose_raw is not None and board_to_marker is None:
                status = "BOARD FOUND — show board + marker together once"
                color = (255, 220, 0)
            else:
                status = "MARKER NOT FOUND"
                color = (60, 60, 255)
            if board_pose_raw is not None and board_corners is not None:
                board_view_corners = board_corners.copy()
                if MIRROR_PREVIEW:
                    board_view_corners[:, 0] = FRAME_WIDTH - board_view_corners[:, 0]
                cv2.drawChessboardCorners(frame, board_pattern,
                    board_view_corners.reshape(-1, 1, 2).astype(np.float32), True)
            cv2.putText(frame, status, (18, 60), cv2.FONT_HERSHEY_SIMPLEX, 0.65, color, 2)
            cv2.putText(
                frame,
                f"PHONE: CONNECTED  |  LAPTOP: {renderer_host}  |  Q: quit" +
                ("" if calibrated else f"  |  [ ] HFOV {hfov:.0f} (uncalibrated)"),
                (18, 30), cv2.FONT_HERSHEY_SIMPLEX, 0.65, (255, 255, 255), 2,
            )
            cv2.imshow("The Wish Gone Wrong - Phone Camera / Hands / Marker", frame)
            sequence = (sequence + 1) & 0xFFFFFFFF
            key = cv2.waitKey(1) & 0xFF
            if key == ord("q"):
                break
            if not calibrated and key in (ord("["), ord("]")):
                hfov = float(np.clip(hfov + (1 if key == ord("]") else -1), 40, 100))
                K = guess_camera_matrix(hfov)

    except KeyboardInterrupt:
        pass
    finally:
        board_executor.shutdown(wait=False, cancel_futures=True)
        hand_worker.stop()
        cap.release()
        hand_sock.close()
        camera_sock.close()
        occlusion_sock.close()
        cv2.destroyAllWindows()
        print("Android landmark sender stopped.")


if __name__ == "__main__":
    main()
