"""Local 2560x1440, 60 fps replay. Coordinates in feature code are half-sized."""

import os
from pathlib import Path
import cv2 as cv
import numpy as np

cv.setNumThreads(2)
OUT = Path("out/pose-20261225")
OUT.mkdir(exist_ok=True, parents=True)
VIDEOS = dict(A="24 - 21.09.45.05", B="24 - 22.50.25.06", C="24 - 23.35.52.07", Q="25 - 00.05.07.08")
ROOT = Path(os.environ.get("IMAO_RECORDINGS", Path.home() / "Videos" / "NVIDIA" / "Desktop"))
GOAL = np.array([11687.81375, -5083.0915625, 340.6255078125])
PRINCIPAL = np.array([639.5, 359.5])
FOCAL = 640 / np.tan(np.deg2rad(37.0))


def cap(key):
    v = cv.VideoCapture(
        str(ROOT / f"Desktop 2026.12.{VIDEOS[key]}.mp4"), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4]
    )
    assert v.isOpened() and v.get(3) == 2560 and v.get(4) == 1440 and abs(v.get(5) - 60) < 0.05
    return v


def rows(key):
    return np.atleast_2d(np.loadtxt(OUT / (key + ".csv"), delimiter=",", skiprows=1))


def gray(key, f):
    a = cv.imread(str(OUT / key / f"{int(f)}.png"), cv.IMREAD_GRAYSCALE)
    if a is None:
        raise FileNotFoundError((key, f))
    return a


def load_video(key, ranges):
    v = cap(key)
    for begin, end, step in ranges:
        first = int(round(begin * 60))
        v.set(1, first)
        for f in range(first, min(round(end * 60), int(v.get(7)))):
            if not v.grab():
                raise RuntimeError((key, f))
            if (f - first) % step:
                continue
            ok, img = v.retrieve()
            assert ok
            yield f, img
    v.release()


RANGES = {
    "Q": [
        (58, 74, 12),
        (74, 81, 6),
        (81, 161, 12),
        (227, 244, 12),
        (244, 251, 6),
        (251, 264, 12),
        (264, 281, 2),
        (281, 309, 12),
    ],
    "C": [(15, 28, 12), (57, 68, 12), (68, 73, 6), (73, 111, 12), (141, 155, 12)],
    "A": [(0, 32, 12), (53, 88, 12), (101, 111, 12), (136, 153, 12)],
    "B": [(4, 27, 12), (44, 56, 12), (77, 97, 12)],
}

if __name__ == "__main__":
    import sys

    for key in sys.argv[1:] or RANGES:
        dst = OUT / key
        dst.mkdir(exist_ok=True)
        for f, img in load_video(key, RANGES[key]):
            a = cv.resize(cv.cvtColor(img, cv.COLOR_BGR2GRAY), (1280, 720), interpolation=cv.INTER_AREA)
            assert cv.imwrite(str(dst / f"{f}.png"), a, [cv.IMWRITE_PNG_COMPRESSION, 1])
        print(key, "cached", len(list(dst.glob("*.png"))), flush=True)
