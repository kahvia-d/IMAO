"""Read a finished or paused --record directory. Never assumes a degrees/count or a level reset."""

import argparse
import csv
import math
from collections import defaultdict
from pathlib import Path
from statistics import median

import cv2
import numpy as np
from scipy.optimize import least_squares
from scipy.spatial.transform import Rotation


def records(root, name):
    with (root / (name + ".csv")).open(encoding="ascii", newline="") as f:
        for row in csv.DictReader(f):
            if None in row or None in row.values():
                raise ValueError("incomplete row in " + name)
            yield row


def turn(a):
    return (a + 180) % 360 - 180


def stable(values):
    if len(values) < 3:
        return None
    diffs = [turn(v - values[0]) for v in values]
    center = median(diffs)
    if sum(abs(d - center) <= 2 for d in diffs) < .8 * len(values):
        return None
    return (values[0] + center) % 360


def heading(frames, start, end):
    """Use settled endpoints for precision and intermediate samples to count north crossings."""
    samples = [(int(f["us"]), float(f["yaw"])) for f in frames
               if f["yaw"] and start - 200000 <= int(f["us"]) <= end + 60000]
    a = stable([y for t, y in samples if t <= start])
    b = stable([y for t, y in samples if t >= end - 160000])
    if a is None or b is None:
        return None
    track = [(start, a)] + [(t, y) for t, y in samples if start < t < end] + [(end, b)]
    turns = [turn(q - p) for (_, p), (_, q) in zip(track, track[1:])]
    if any(abs(d) > 95 or t1 - t0 > 240000 for d, (t0, _), (t1, _) in zip(turns, track, track[1:])):
        return None
    total = sum(turns)
    if max(turns) > 15 and min(turns) < -15:
        return None
    return total


def visual_only(frames):
    """Diagnostic for a single short pan with no input packets. Never infer mouse gain."""
    good = [f for f in frames if f["yaw"] and int(f["us"]) >= 900000]
    if len(good) < 6:
        return None
    first, last = int(good[0]["us"]), int(good[-1]["us"])
    if last - first < 800000:
        return None
    left = stable([float(f["yaw"]) for f in good if int(f["us"]) <= first + 250000])
    right = stable([float(f["yaw"]) for f in good if int(f["us"]) >= last - 250000])
    return None if left is None or right is None else turn(right - left)


def rotation(pairs, width, height):
    """Fit a single camera rotation and common focal length to static scenery, rejecting parallax."""
    if len(pairs) < 22:
        return None
    p = np.unique(np.asarray(pairs, dtype=np.float64), axis=0)
    if len(p) < 22:
        return None
    # Normalize pixel coordinates by width, preserving equal focal lengths on both axes.
    p = (p - [(width - 1)/2, (height - 1)/2] * 2) / width
    _, mask = cv2.findHomography(p[:, :2], p[:, 2:], cv2.RANSAC, .0025)
    if mask is None:
        return None
    pts = p[mask.ravel() > 0]
    if len(pts) < max(20, len(p) * .38) or np.ptp(pts[:, 0]) < .23 or np.ptp(pts[:, 1]) < .1:
        return None
    dx, dy = np.median(pts[:, 2:] - pts[:, :2], axis=0)
    if math.hypot(dx, dy) < .022:
        return None

    def residual(v):
        rays = np.column_stack((pts[:, :2], np.full(len(pts), v[3])))
        new = Rotation.from_rotvec(v[:3]).apply(rays)
        observed = new[:, :2] * v[3] / np.maximum(new[:, 2:], .01)
        return (observed - pts[:, 2:]).ravel()

    fit = least_squares(residual, [-dy / .7, dx / .7, 0, .7],
                        bounds=([-1.4, -1.4, -.6, .24], [1.4, 1.4, .6, 2.]),
                        loss="soft_l1", f_scale=.0008)
    error = np.linalg.norm(fit.fun.reshape(-1, 2), axis=1)
    if not fit.success or any(fit.active_mask) or np.percentile(error, 75) > .0018:
        return None
    # For a pure vertical sweep the world-to-camera X rotation has the opposite sign.
    pitch, pan, roll = -np.degrees(fit.x[:3])
    focal = fit.x[3]
    fov = math.degrees(2 * math.atan(.5 / focal))
    return float(pitch), float(pan), float(roll), fov, float(np.median(error) * width), len(pts)


def analyze(root):
    events, frames, raw, points = (defaultdict(list) for _ in range(4))
    for r in records(root, "events"):
        events[int(r["trial"])].append(r["event"])
    for r in records(root, "mouse"):
        raw[int(r["trial"])].append(tuple(int(r[f]) for f in ("us", "dx", "dy")))
    for r in records(root, "frames"):
        frames[int(r["trial"])].append(r)
    for r in records(root, "matches"):
        points[int(r["trial"]), int(r["pose"])].append([float(r[k]) for k in ("x0", "y0", "x1", "y1")])
    results = []
    if not events:
        print("no trial was started")
    for trial, markers in events.items():
        obs = frames[trial]
        poses = [r for r in obs if int(r["pose"])]
        print(f"trial {trial}  {markers[-1]}  mouse={len(raw[trial])}  "
              f"fan={sum(bool(r['yaw']) for r in obs)}/{len(obs)}  stops={len(poses)}")
        if len(markers) < 2 or markers[-1] not in ("reset", "timeout", "stop", "focus_lost"):
            print("  skip: trial still active or interrupted")
            continue
        if not raw[trial]:
            delta = visual_only(obs)
            if delta is not None:
                print(f"  visual only: endpoint yaw difference={delta:+.2f}deg")
            for after in poses[1:]:
                pose = int(after["pose"])
                fit = rotation(points[trial, pose], int(after["width"]), int(after["height"]))
                if fit:
                    pitch, pan, roll, fov, error, count = fit
                    print(f"  visual only: pose {pose-1}->{pose} pitch~{pitch:+.2f}deg "
                          f"pan~{pan:+.2f}deg HFOV~{fov:.1f}deg error={error:.2f}px inliers={count}")
                else:
                    print(f"  visual only: pose {pose-1}->{pose} insufficient scene evidence")
            print("  skip: no mouse displacement, cannot estimate sensitivity")
            continue
        if len(poses) < 2:
            print("  skip: need two settled views after reset")
            continue
        for before, after in zip(poses, poses[1:]):
            t0, t1 = int(before["us"]), int(after["us"])
            motion = [(t, x, y) for t, x, y in raw[trial] if t0 < t <= t1]
            if not motion:
                print("  skip: no relative movement")
                continue
            dx = sum(x for _, x, _ in motion)
            dy = sum(y for _, _, y in motion)
            horizontal = abs(dx) >= abs(dy)
            main = dx if horizontal else dy
            distance = sum(abs(x if horizontal else y) for _, x, y in motion)
            axis = "horizontal" if horizontal else "vertical"
            duration = (motion[-1][0] - motion[0][0]) / 1000
            print(f"  {axis}  dx={dx} dy={dy}  {duration:.1f}ms")
            if abs(main) < 10 or min(abs(dx), abs(dy)) > .22 * abs(main) or distance > 1.15 * abs(main):
                print("  skip: short, mixed axes or reversal")
                continue
            if motion[0][0] - t0 < 80000 or t1 - motion[-1][0] < 400000:
                print("  skip: insufficient settling time")
                continue
            yaw = heading(obs, motion[0][0], t1)
            pose = int(after["pose"])
            width, height = int(after["width"]), int(after["height"])
            fit = rotation(points[trial, pose], width, height)
            if fit is not None:
                pitch, pan, roll, fov, error, count = fit
                print(f"  scene pitch~{pitch:+.3f}deg  pan~{pan:+.3f}deg  roll~{roll:+.3f}deg"
                      f"  HFOV~{fov:.1f}deg  median={error:.2f}px  inliers={count}")
            else:
                print("  scene: insufficient evidence for rotation")
            if yaw is None:
                print("  skip: minimap missing, unstable or discontinuous")
                continue
            print(f"  minimap yaw={yaw:+.2f}deg")
            if horizontal:
                if abs(yaw) < 5:
                    print("  skip: yaw too small")
                    continue
                if fit and abs(turn(pan - yaw)) > max(3, abs(yaw) * .18):
                    print("  skip: scene and fan disagree")
                    continue
                gain = yaw / dx
            else:
                if not fit or abs(pitch) < 3 or abs(yaw) > max(2.5, abs(pitch) * .25) or abs(roll)>2 or abs(pan)>max(2.5,abs(pitch)*.25):
                    print("  skip: no reliable vertical-only rotation")
                    continue
                gain = pitch / -dy
            print(f"  {axis} gain={gain:+.6f} deg/count")
            results.append((trial, axis, main, gain, duration))
    for axis in ("horizontal", "vertical"):
        group = [r for r in results if r[1] == axis]
        if not group:
            print(f"{axis}: no usable measurements")
            continue
        gains = [r[3] for r in group]
        repeated = len(set(r[0] for r in group)) >= 3 and min(r[2] for r in group) < 0 < max(r[2] for r in group)
        consistent = max(gains)-min(gains) <= .15 * abs(median(gains))
        label = "candidate" if repeated and consistent else "inconclusive"
        print(f"{axis}: {label}  n={len(group)}  median={median(gains):+.6f}  "
              f"range=[{min(gains):+.6f},{max(gains):+.6f}] deg/count")
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session", type=Path)
    args = parser.parse_args()
    if not analyze(args.session):
        raise SystemExit(2)
