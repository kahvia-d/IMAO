"""Export short original sequences for offline visual comparison. No audio."""

from pathlib import Path
import sys
import cv2 as cv
from run import OUT

SCENES = [
    ("A", 78, 80, "转身跑动"),
    ("A", 52, 54, "横向急转"),
    ("A", 68, 70, "近静止对照"),
    ("Q", 245.8, 247.8, "高速前飞"),
    ("N", 223.2, 226.2, "雨夜下压"),
    ("M", 256, 258, "草坡误读"),
]


def capture():
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    import stream

    folder = OUT / "sequences"
    folder.mkdir(exist_ok=True)
    cv.setNumThreads(1)
    for k in "AQNM":
        if k in "AQ":
            v = stream.cap(k)
        else:
            path = stream.src if k == "N" else stream.src.with_name("Desktop 2026.12.25 - 10.29.35.01.mp4")
            v = cv.VideoCapture(str(path), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
        if not v.isOpened() or (v.get(3), v.get(4)) != (2560, 1440) or abs(v.get(5) - 60) > 0.04:
            raise IOError(k)
        for key, start, end, _ in sorted(SCENES):
            if key != k:
                continue
            lo, hi = round(start * 60), round(end * 60)
            v.set(1, lo)
            for i in range(lo, hi):
                if not v.grab() or int(v.get(1)) != i + 1:
                    raise IOError((k, i))
                if i % 2:
                    continue
                ok, im = v.retrieve()
                if not ok:
                    raise IOError((k, i))
                # Exclude the bottom account and coordinate strip from this presentation.
                im = cv.resize(im[:1392], (960, 522), interpolation=cv.INTER_AREA)
                if not cv.imwrite(str(folder / f"{k}{i}.jpg"), im, [cv.IMWRITE_JPEG_QUALITY, 90]):
                    raise IOError((k, i))
            print(k, start, end, flush=True)
        v.release()


if __name__ == "__main__":
    capture()
