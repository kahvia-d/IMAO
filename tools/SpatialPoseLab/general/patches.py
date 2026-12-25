"""Causal large-motion fallback. Estimate only from adjacent scenery crops.
Both directions refer to the same pair ending at the current observation.
"""

from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import cv2 as cv
import numpy as np


def patches(im):
    im = im.copy()
    im[95:, 70:244] = 0
    im[95:, 610:790] = 0
    h = cv.resize(im, (445, 192), interpolation=cv.INTER_AREA).astype(np.float32)
    return h - cv.GaussianBlur(h, (0, 0), 4)


def register(a, b):
    pts = []
    for x in range(135, 298, 11):
        for y in range(16, 175, 14):
            # Exclude high contrast interface ribbons, center, sides
            if not usable(x, y):
                continue
            r = 11
            p = a[y - r : y + r, x - r : x + r]
            if p.std() < 0.55:
                continue
            L = max(0, x - 86)
            T = max(0, y - 81)
            m = cv.matchTemplate(b[T : y + 81, L : x + 86], p, cv.TM_CCOEFF_NORMED)
            _, s, _, (u, v) = cv.minMaxLoc(m)
            if s < 0.43:
                continue
            qx, qy = L + u + r, T + v + r
            if not usable(qx, qy):
                continue
            m[max(0, v - 4) : v + 5, max(0, u - 4) : u + 5] = -1
            if cv.minMaxLoc(m)[1] > s * 0.94:
                continue
            pts.append((x, y, qx - x, qy - y, s))
    return np.array(pts).reshape(-1, 5)


def usable(x, y):
    return not (
        (y < 65 and abs(x - 215) > 96)
        or (y > 66 and abs(x - 215) < 57)
        or (y > 51 and 89 < abs(x - 215) < 158)
        or (y < 22 and abs(x - 215) < 72)
    )


def solve(a, b):
    p = register(a, b)
    back = register(b, a)
    back[:, :2] += back[:, 2:4]
    back[:, 2:4] *= -1
    p = np.vstack((p, back))
    p = p[np.hypot(p[:, 2], p[:, 3]) >= 5]
    if len(p) < 4:
        return (0, 0, 0, 0)
    xy = p[:, :2] + 0.5 * p[:, 2:4]
    dist = np.linalg.norm(p[:, None, 2:4] - p[None, :, 2:4], axis=2)
    consensus = np.maximum(0, 1 - (dist / 7) ** 2)
    n = consensus @ p[:, 4]
    j = n.argmax()
    keep = dist[j] < 6
    pts = p[keep]
    xy = xy[keep]
    x, y = ((xy - [214.75, 149.75]) / 425.0).T
    u, v = pts[:, 2:4].T
    tilt = np.median((v - u * x * y) / (1 + y * y))
    return tilt, len(pts), np.ptp(x) * 425, np.median(u)


def run(k):
    d = Path("out/pose-general-1225")
    a = np.memmap(d / f"{k}.frames", "u1", mode="r").reshape(-1, 384 * 890 + 44)
    t = a[:, :4].copy().view("i4").ravel()
    f = np.genfromtxt(d / f"trace-{k}.diag", names=True, delimiter=",")
    g = np.genfromtxt(d / f"masked-{k}.diag", names=True, delimiter=",")
    assert len(f) == len(t) == len(g)
    for diag in [f, g]:
        np.testing.assert_allclose(diag["time"] * 0.000060, t, rtol=0, atol=0.001)
    out = np.zeros((len(t), 5))
    out[:, 0] = t
    cache = None
    for i in range(1, len(t)):
        # Compute the union once. Each run gates on its own initial and final counts.
        if t[i] - t[i - 1] != 2 or min(f["n"][i], g["n"][i]) > 42:
            continue
        prev = cache[1] if cache and cache[0] == i - 1 else patches(a[i - 1, 44:].reshape(384, 890))
        curr = patches(a[i, 44:].reshape(384, 890))
        cache = (i, curr)
        out[i, 1:] = solve(prev, curr)
    np.savetxt(d / f"{k}.patch", out, fmt="%d %.6f %d %.2f %.2f")
    print(k, "sampled", sum(np.minimum(f["n"], g["n"]) <= 42), "consensus", sum(out[:, 2] >= 8), flush=True)


if __name__ == "__main__":
    import sys

    cv.setNumThreads(1)
    with ThreadPoolExecutor(max_workers=5) as jobs:
        list(jobs.map(run, sys.argv[1] if len(sys.argv) > 1 else "NQMCB"))
