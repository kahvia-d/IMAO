"""Adjacent-frame recovery at quarter resolution. The coarse image only proposes shifts."""

import cv2 as cv
import numpy as np
from patches import usable


def grid():
    return [(x, y) for x in range(135, 298, 11) for y in range(16, 175, 14) if usable(x, y)]


seeds = grid()


def locate(a, b):
    p = cv.resize(a, (223, 96), interpolation=cv.INTER_AREA)
    q = cv.resize(b, (223, 96), interpolation=cv.INTER_AREA)
    found = []
    for sign, small, other, old, new in [(1, p, q, a, b), (-1, q, p, b, a)]:
        for x, y in seeds:
            u, v = x // 2, y // 2
            block = small[v - 6 : v + 6, u - 6 : u + 6]
            if cv.meanStdDev(block)[1][0, 0] < 0.42:
                continue
            top = max(0, v - 41)
            cost = cv.matchTemplate(
                other[top : v + 41, u - 43 : u + 43], block, cv.TM_CCOEFF_NORMED
            )
            _, sim, _, (i, j) = cv.minMaxLoc(cost)
            if sim < 0.38:
                continue
            dx, dy = 2 * (i - 37), 2 * (j + top + 6 - v)
            if dx * dx + dy * dy < 10 or not usable(x + dx, y + dy):
                continue
            cost[max(0, j - 2) : j + 3, max(0, i - 2) : i + 3] = -1
            if cv.minMaxLoc(cost)[1] > sim * 0.96:
                continue
            a0 = x + dx - 13
            b0 = max(0, y + dy - 13)
            area = new[b0 : y + dy + 13, a0 : x + dx + 13]
            if area.shape[0] < 22:
                continue
            fine = cv.matchTemplate(
                area, old[y - 11 : y + 11, x - 11 : x + 11], cv.TM_CCOEFF_NORMED
            )
            _, s, _, (i, j) = cv.minMaxLoc(fine)
            xx, yy = a0 + i + 11, b0 + j + 11
            if s >= 0.43 and usable(xx, yy) and (xx - x) ** 2 + (yy - y) ** 2 >= 25:
                found.append(((xx + x) * 0.5, (yy + y) * 0.5, sign * (xx - x), sign * (yy - y), s))
    if len(found) < 4:
        return 0, 0, 0, 0
    p = np.array(found)
    dist = np.linalg.norm(p[:, None, 2:4] - p[None, :, 2:4], axis=2)
    score = np.maximum(0, 1 - (dist / 7) ** 2) @ p[:, 4]
    s = p[dist[score.argmax()] < 6]
    x, y = ((s[:, :2] - [214.75, 149.75]) / 425.0).T
    u, v = s[:, 2:4].T
    return np.median((v - u * x * y) / (1 + y * y)), len(s), np.ptp(x) * 425, np.median(u)


def recover(candidate, previous, v):
    dz, n, width, _ = candidate
    val = np.degrees(np.arctan(dz * np.tan(np.radians(v[13] * 0.5)) / 320))
    if n < 8 or abs(val) < 0.92 or abs(val) > 9:
        return v[6]
    if width < 66 and (n < 13 or previous * val <= 0 or abs(previous - val) > 2.2):
        return v[6]
    if abs(val) < abs(v[6]) + 0.42 or val * v[6] < -0.5:
        return v[6]
    if v[10] < 9 and previous * val < 0 and abs(previous) > 1:
        return v[6]
    if v[10] >= 9 and abs(val - v[6]) > 4 and n < 16:
        return v[6]
    return val
