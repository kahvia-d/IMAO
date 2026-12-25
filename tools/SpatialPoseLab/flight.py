"""Translation-aware two-view experiment. Film each frame independently of the labels."""

from functools import lru_cache
import csv
from lab import cv, np, OUT, rows, PRINCIPAL
from features import features, match
from rotation import basis
from flight_frames import flight_queries, OFFSETS


@lru_cache(128)
def sky(k, f):
    p, d = features(k, f)
    # Remove lower HUD, banners and most of the character. Hold the chest out.
    keep = (p[:, 1] < 298) & (abs(p[:, 0] - 640) < 450)
    return p[keep], d[keep]


def estimate(key, s, f, j, h, angle, offset):
    """Transform player displacement from world to camera basis using recovered t."""
    p1, p2 = s[j][1:4], s[f][1:4]
    if min(s[j][4], s[f][4]) < 0.8:
        return
    dist = np.linalg.norm(p2 - p1)
    if not 12 < 60 * dist / (f - j) < 48:
        return
    a, A = sky(key, j)
    b, B = sky(key, f)
    i, u = match(A, B, 0.79).T
    if len(i) < 18:
        return
    x, y = a[i], b[u]
    focal = 640 / np.tan(np.radians(angle * 0.5))
    K = np.array([[focal, 0, PRINCIPAL[0]], [0, focal, PRINCIPAL[1]], [0, 0, 1.0]])
    cv.setRNGSeed(48)
    E, m = cv.findEssentialMat(x, y, K, method=cv.RANSAC, prob=0.999, threshold=0.8, maxIters=1500)
    if E is None or E.shape != (3, 3):
        return
    n, R, t, inliers = cv.recoverPose(E, x, y, K, mask=m)
    if n < 15 or n < len(x) * 0.38:
        return
    pts = y[inliers.ravel() != 0]
    if np.ptp(pts[:, 0]) < 270 or np.ptp(pts[:, 1]) < 70:
        return
    # t points from second to first centre, expressed in second camera coordinates.
    v = -t[:, 0]
    arm = (np.eye(3) - R) @ np.array([offset, 0, 6.3])
    m = v @ arm
    disc = dist * dist - arm @ arm + m * m
    if disc <= 0:
        return
    travel = v * (np.sqrt(disc) - m) + arm
    right, up, forward = basis(h, 0) @ (p2 - p1)
    if forward < 1 or travel[2] < 1:
        return
    pitch = np.degrees(np.arctan2(up, forward) + np.arctan2(travel[1], travel[2]))
    if abs(pitch) > 42 or abs(right - travel[0]) > max(1.8, dist * 0.14):
        return
    return pitch, n


def run():
    maps = {k: {int(r[0]): r for r in rows(k)} for k in "CBQ"}
    with (OUT / "epipolar.csv").open("w", newline="") as dst:
        writer = csv.writer(dst)
        writer.writerow(["key", "frame", "yaw", "angle", "offset", "count", "pitch", *OFFSETS])
        for key, f in flight_queries():
            s = maps[key]
            answer = [np.nan] * len(OFFSETS)
            h = angle = offset = pitch = np.nan
            if f in s and s[f][5] >= 0 and s[f][4] >= 0.8:
                h = s[f][5]
                speeds = [
                    np.linalg.norm(s[f][1:4] - s[f - d][1:4]) * 60 / d
                    for d in OFFSETS
                    if f - d in s and s[f - d][4] >= 0.8
                ]
                if speeds:
                    angle, offset = (94.0, 0.0) if np.median(speeds) > 29 else (86.0, 1.15)
                    for l, d in enumerate(OFFSETS):
                        if f - d not in s:
                            continue
                        pair = estimate(key, s, f, f - d, h, angle, offset)
                        if pair is not None:
                            answer[l] = pair[0]
            v = np.array([p for p in answer if np.isfinite(p)])
            if len(v) >= 2:
                agree = abs(v - np.median(v)) < 2
                if agree.sum() >= 2 and agree.sum() > len(v) / 2:
                    pitch = np.median(v[agree])
            writer.writerow([key, f, h, angle, offset, len(v), pitch, *answer])


if __name__ == "__main__":
    run()
