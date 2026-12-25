"""Local-only keyframes. The only input from the label files here is a frame number."""

import csv
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import cv2 as cv
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from lab import cap, OUT, rows, gray

D = Path("out/pose3d-20261225")
IMG = D / "images"
FEAT = D / "features"
RUNS = {
    "A": [(0, 26, 30, "g"), (26, 56, 40, "g"), (56, 88, 30, "g"), (142, 153, 36, "g")],
    "B": [(2, 22, 30, "g"), (37, 42, 20, "f"), (48, 55, 20, "f"), (65, 75, 20, "f"), (82, 90, 20, "f")],
    "C": [(12, 27, 20, "f"), (56, 72, 20, "f"), (74, 110, 30, "g"), (144, 155, 20, "f")],
}


def test_frames():
    q = set()
    for file, mode in [("body", "g"), ("flight-body", "f")]:
        with (OUT / (file + ".csv")).open() as src:
            for r in csv.DictReader(src):
                if r.get("key", "Q") == "Q":
                    q.add((int(r["frame"]), mode))
    return sorted(q)


def mask(gray):
    m = np.zeros(gray.shape, np.uint8)
    m[53:598, 60:1190] = 255
    for x, y, X, Y in [
        (0, 0, 212, 246),
        (1070, 0, 1280, 350),
        (830, 490, 1280, 720),
        (396, 495, 866, 720),
        (430, 0, 841, 82),
        (0, 104, 423, 192),
        (830, 104, 1280, 192),
        (555, 158, 732, 249),
        (503, 242, 815, 720),
        (0, 302, 436, 378),
        (824, 299, 1280, 382),
        (346, 245, 452, 427),
        (824, 244, 925, 426),
    ]:
        m[y:Y, x:X] = 0
    m[cv.dilate((gray > 225).astype(np.uint8), np.ones((35, 35), np.uint8)) > 0] = 0
    return m


def encode(name, im):
    path = FEAT / (name + ".npz")
    if path.exists():
        return
    m = mask(im)
    kp, d = cv.SIFT_create(0, 3, 0.008, 12, 1.45).detectAndCompute(im, m)
    if not kp:
        np.savez(path, xy=np.empty((0, 2), np.float32), d=np.empty((0, 128), np.uint8))
        return
    dist = cv.distanceTransform(m, cv.DIST_L2, 3)
    count = {}
    ids = []
    for i in sorted(range(len(kp)), key=lambda i: -kp[i].response):
        p = kp[i]
        x, y = np.rint(p.pt).astype(int)
        if dist[y, x] < max(5, 2.4 * p.size):
            continue
        tile = (x // 90, y // 80)
        if count.get(tile, 0) >= 42:
            continue
        count[tile] = count.get(tile, 0) + 1
        ids.append(i)
        if len(ids) == 1540:
            break
    xy = np.array([kp[i].pt for i in ids], np.float32).reshape(-1, 2)
    d = d[ids]
    des = np.sqrt(d / np.maximum(1, d.sum(axis=1, keepdims=True)))
    np.savez(path, xy=xy, d=np.clip(np.rint(des * 512), 0, 255).astype(np.uint8))


def feats(name):
    with np.load(FEAT / (name + ".npz")) as ar:
        return ar["xy"], ar["d"].astype(np.float32)


def frame_name(key, f, mode):
    return f"{mode}{key}{f:05d}.png"


def extract(key):
    if key == "Q":
        for f, mode in test_frames():
            encode(frame_name(key, f, mode), gray(key, f))
        return
    v = cap(key)
    table = {int(row[0]): row for row in rows(key)}
    for a, b, stride, mode in RUNS[key]:
        v.set(1, a * 60)
        for f in range(a * 60, b * 60):
            if not v.grab():
                raise RuntimeError((key, f))
            if (f - a * 60) % stride:
                continue
            name = frame_name(key, f, mode)
            if (IMG / name).exists() and (FEAT / (name + ".npz")).exists():
                continue
            ok, im = v.retrieve()
            assert ok and int(v.get(1)) == f + 1
            g = cv.resize(cv.cvtColor(im, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA)
            # COLMAP needs an image header. Store just the masked scenery, without IDs.
            assert cv.imwrite(
                str(IMG / name), cv.bitwise_and(g, mask(g)), [cv.IMWRITE_PNG_COMPRESSION, 1]
            )
            encode(name, g)
    v.release()
    print(key, len(list(IMG.glob("?" + key + "*.png"))), flush=True)


if __name__ == "__main__":
    import sys

    for folder in (IMG, FEAT):
        folder.mkdir(parents=True, exist_ok=True)
    cv.setNumThreads(1)
    with ThreadPoolExecutor(4) as ex:
        list(ex.map(extract, sys.argv[1:] or "ABCQ"))
