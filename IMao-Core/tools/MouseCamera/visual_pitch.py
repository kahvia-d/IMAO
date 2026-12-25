"""Offline pitch tracking from a narrow strip of distant scenery.

A manual recenter supplies the first pitch. No OCR, input packets, minimap,
navigation symbols, coordinates or landmarks are used by the tracker.
"""

import argparse
import csv
from pathlib import Path
from dataclasses import dataclass
import math
import numpy as np
import cv2


@dataclass(frozen=True)
class Motion:
    pitch: float
    yaw_delta: float  # Relative to the matched strip, not necessarily the previous frame.
    count: int
    sectors: int


def estimate(points, pitch, focal, center):
    """Project paired rays onto the unit sphere. Pan keeps elevation fixed."""
    if len(points) < 8:
        return None
    x, y, a, b = ((points - np.tile(center, 2)) / focal).T
    p = math.radians(pitch)
    elevation = (math.sin(p) - y * math.cos(p)) / np.sqrt(1 + x * x + y * y)
    arg = elevation * np.sqrt(1 + a * a + b * b) / np.sqrt(1 + b * b)
    tilt = np.arcsin(np.clip(arg, -1, 1)) + np.arctan(b)
    turn = np.arctan2(x, math.cos(p) + y * math.sin(p)) - np.arctan2(a, np.cos(tilt) + b * np.sin(tilt))
    paired = np.degrees(np.column_stack((tilt, turn)))
    valid = (abs(arg) < 1) & (abs(paired[:, 0] - pitch) < 15) & (abs(paired[:, 1]) < 25)
    if valid.sum() < 8:
        return None
    m = np.median(paired[valid], axis=0)
    near = valid & (np.abs(paired[:, 0] - m[0]) < 0.18) & (np.abs(paired[:, 1] - m[1]) < 0.42)
    count = int(near.sum())
    sectors = (points[near, 0] // 64).astype(int)
    occupied = np.unique(sectors)
    if count < max(8, len(points) * 0.38) or len(occupied) < 3:
        return None
    if np.ptp(points[near, 0]) < 140:
        return None
    q, r = np.median(paired[near], axis=0)
    return Motion(float(q), float(r), count, len(occupied))


def correspondences(first, second, dense=False):
    args = (600, 0.0002, 7) if dense else (220, 0.001, 11)
    xy = cv2.goodFeaturesToTrack(first, *args, blockSize=5)
    if xy is None or len(xy) < 8:
        return np.empty((0, 4))
    opts = dict(
        winSize=(21, 21),
        maxLevel=3,
        minEigThreshold=1.0e-6,
        criteria=(cv2.TERM_CRITERIA_COUNT | cv2.TERM_CRITERIA_EPS, 20, 0.02),
    )
    dest, ok, err = cv2.calcOpticalFlowPyrLK(first, second, xy, None, **opts)
    back, rev, _ = cv2.calcOpticalFlowPyrLK(second, first, dest, None, **opts)
    good = (ok & rev).ravel().astype(bool) & (np.linalg.norm(xy - back, axis=2).ravel() < 0.8)
    h, w = first.shape
    good &= (err.ravel() < 10) & np.all((dest[:, 0] >= 3) & (dest[:, 0] < (w - 3, h - 3)), axis=1)
    return np.hstack([xy[good, 0], dest[good, 0]])


def keypoints(strip):
    sift = cv2.SIFT_create(nfeatures=500, contrastThreshold=0.004, edgeThreshold=14)
    kp, descr = sift.detectAndCompute(strip, None)
    return np.array([p.pt for p in kp]), descr


def candidates(ref, cur):
    a, r = ref
    b, c = cur
    empty = np.empty((0, 4))
    if min(len(a), len(b)) < 8:
        return empty
    bf = cv2.BFMatcher()

    def matches(left, right):
        return {
            (u.queryIdx, u.trainIdx)
            for u, v in bf.knnMatch(left, right, k=2)
            if u.distance < 0.82 * v.distance
        }

    pairs = matches(r, c) & {(j, i) for i, j in matches(c, r)}
    if not pairs:
        return empty
    return np.unique([np.r_[a[i], b[j]] for i, j in sorted(pairs)], axis=0)


class Tracker:
    def __init__(self, fov=74.0, start=-7.5):
        if not (30 < fov < 140 and abs(start) < 70):
            raise ValueError("Invalid camera calibration")
        self.focal = 640 / math.tan(math.radians(fov / 2))
        self.pitch = start
        self.center = (429.5, 299.5)
        self.refs = []
        self.cache = {}

    def get(self, ref):
        t, strip, p = ref
        if t not in self.cache:
            self.cache[t] = keypoints(strip)
        return self.cache[t]

    def push(self, gray, seconds):
        if gray.shape != (97, 890) or gray.dtype != np.uint8 or not math.isfinite(seconds):
            raise ValueError("Expected a timestamped 890x97 grayscale strip")
        strip = gray.copy()
        if not self.refs:
            self.refs.append((seconds, strip, self.pitch))
            return Motion(self.pitch, 0, 0, 0)
        age = seconds - self.refs[-1][0]
        if not 0 < age <= 0.85:
            return None
        # Never advance on a failed match. For brief gaps try the reverse
        # direction and then descriptor matching against recent clear views.
        result = None
        newer = None
        for i, ref in enumerate(reversed(self.refs)):
            when, first, pitch = ref
            if seconds - when > 0.95:
                break

            def solve(pts):
                return estimate(pts, pitch, self.focal, self.center)

            if i == 0:
                result = solve(correspondences(first, strip))
                if result:
                    break
            if age < 0.055:
                break
            if i < 3:
                result = solve(correspondences(strip, first)[:, [2, 3, 0, 1]])
                if result:
                    break
            if i == 0:
                result = solve(correspondences(strip, first, True)[:, [2, 3, 0, 1]])
                if result:
                    break
            if age > 0.1:
                if newer is None:
                    newer = keypoints(strip)
                result = solve(candidates(self.get(ref), newer))
                if result:
                    break
        if result is None:
            return None
        if abs(result.pitch) > 70:
            return None
        self.pitch = result.pitch
        self.refs.append((seconds, strip, self.pitch))
        if len(self.refs) > 5:
            self.cache.pop(self.refs.pop(0)[0], None)
        return result


class PositionGuard:
    """Display-only continuity check for on-foot replay. Never seeds localization."""

    stationary_window = 0.4

    def __init__(self):
        self.time = None
        self.point = None
        self.confirmed = False
        self.stationary = False

    def observe(self, seconds, xyz, score):
        if not (
            0.8 <= score <= 1 and math.isfinite(seconds) and len(xyz) == 3 and all(map(math.isfinite, xyz))
        ):
            return None
        if self.time is not None and seconds <= self.time:
            return None
        elapsed = seconds - self.time if self.time is not None else math.inf
        fresh = elapsed <= (0.6 if self.confirmed else self.stationary_window)
        self.stationary = False
        if fresh:
            # Quantized coordinates plus a generous allowance for sprinting.
            if (
                math.dist(xyz[:2], self.point[:2]) > 2 + 22 * elapsed
                or abs(xyz[2] - self.point[2]) > 2 + 24 * elapsed
            ):
                if self.confirmed:
                    return None
                # A contested first reading has no authority. Restart the pair
                # so two isolated OCR errors cannot confirm each other.
                fresh = False
        self.stationary = fresh and self.point == tuple(xyz)
        self.time, self.point, self.confirmed = seconds, tuple(xyz), fresh
        return self.read(seconds)

    def read(self, seconds):
        if self.confirmed and 0 <= seconds - self.time <= (self.stationary_window if self.stationary else 0.2):
            return self.point
        return None


def extract_strip(frame):
    """Only the upper scenery band of a 16:9 recording, away from this clip's HUD."""
    height, width = frame.shape[:2]
    if abs(width / height - 16 / 9) > 0.005 or height < 540:
        raise ValueError("Expected a 16:9 client recording at 540p or higher")
    region = frame[
        round(120 * height / 1440) : round(314 * height / 1440),
        round(420 * width / 2560) : round(2200 * width / 2560),
    ]
    return cv2.resize(cv2.cvtColor(region, cv2.COLOR_BGR2GRAY), (890, 97), interpolation=cv2.INTER_AREA)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording", type=Path)
    parser.add_argument("output", type=Path, help="New CSV file")
    parser.add_argument("--first-frame", type=int, required=True, help="Zero-based settled recenter frame")
    parser.add_argument("--initial-pitch", type=float, default=-7.5)
    parser.add_argument("--horizontal-fov", type=float, default=74)
    parser.add_argument("--stride", type=int, default=2, help="Use 2 for 60 fps or 1 for 30 fps")
    args = parser.parse_args()
    if args.first_frame < 0 or args.stride < 1:
        parser.error("Invalid frame range")
    cv2.setNumThreads(2)
    tracker = Tracker(args.horizontal_fov, args.initial_pitch)
    capture = cv2.VideoCapture(str(args.recording))
    try:
        fps = capture.get(cv2.CAP_PROP_FPS)
        if not capture.isOpened() or not 0 < fps < 1000:
            parser.error("Cannot open recording or read its frame rate")
        if args.first_frame and not capture.set(cv2.CAP_PROP_POS_FRAMES, args.first_frame):
            parser.error("Cannot seek to the requested frame")
        frame = args.first_frame
        tracked = missing = 0
        with args.output.open("x", newline="", encoding="utf-8") as dest:
            out = csv.writer(dest)
            out.writerow(["frame", "seconds", "pitch", "inliers", "sectors", "status"])
            while capture.grab():
                if (frame - args.first_frame) % args.stride == 0:
                    ok, pixels = capture.retrieve()
                    if not ok:
                        raise RuntimeError(f"Cannot decode frame {frame}")
                    m = tracker.push(extract_strip(pixels), frame / fps)
                    if m is None:
                        missing += 1
                        out.writerow([frame, frame / fps, "", 0, 0, "no match"])
                    else:
                        tracked += 1
                        out.writerow(
                            [
                                frame,
                                frame / fps,
                                m.pitch,
                                m.count,
                                m.sectors,
                                "reference" if frame == args.first_frame else "tracked",
                            ]
                        )
                frame += 1
        if tracked < 2:
            parser.error("No usable frame pairs after the reference")
        if frame + 1 < capture.get(cv2.CAP_PROP_FRAME_COUNT):
            raise RuntimeError(f"Decoding ended prematurely at frame {frame}")
        print(f"Frames with a pitch (including reference) {tracked}, unavailable {missing}")
    finally:
        capture.release()


if __name__ == "__main__":
    main()
