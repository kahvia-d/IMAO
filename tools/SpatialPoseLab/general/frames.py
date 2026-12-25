"""Extract selected original frames for the local measurement viewer."""

from pathlib import Path
import sys
import cv2 as cv

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "field"))
OUT = Path("out/pose-general-1225")
SAMPLES = {
    "N": [226, 266, 157, 285, 347],
    "Q": [76, 78, 79.5, 246, 247.7, 138, 142, 146],
    "M": [256.2, 257.4, 258.6, 269, 288, 293],
    "C": [70.5, 72.3, 109, 152.5],
    "B": [89.3],
}


def capture():
    import stream

    dst = OUT / "views"
    dst.mkdir(exist_ok=True)
    for k, values in SAMPLES.items():
        if k in "NM":
            path = stream.src if k == "N" else stream.src.with_name("Desktop 2026.12.25 - 10.29.35.01.mp4")
            v = cv.VideoCapture(str(path), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
        else:
            v = stream.cap(k)
        for t in sorted(values):
            i = round(t * 60)
            if int(v.get(1)) > i or v.get(1) + 60 < i:
                v.set(1, i)
            while int(v.get(1)) < i:
                if not v.grab():
                    raise IOError((k, i))
            ok, img = v.read()
            if not ok or int(v.get(1)) != i + 1:
                raise IOError((k, i))
            img = cv.resize(img, (1280, 720), interpolation=cv.INTER_AREA)
            if not cv.imwrite(str(dst / f"{k}{i}.jpg"), img, [1, 93]):
                raise IOError((k, i))
        v.release()


if __name__ == "__main__":
    capture()
