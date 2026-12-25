"""Capture only offline replay observations, never a running client."""

from pathlib import Path
import sys, subprocess, os, csv, struct

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "mapless"))
from missing import load, decode
from windows import cv, np

D = Path("out/field-20261225")
src = (
    Path(os.environ.get("IMAO_RECORDINGS", Path.home() / "Videos/NVIDIA/Desktop"))
    / "Desktop 2026.12.25 - 02.26.36.09.mp4"
)


def run():
    D.mkdir(exist_ok=True)
    (D / "snap").mkdir(exist_ok=True)
    v = cv.VideoCapture(str(src), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 5])
    assert v.isOpened() and int(v.get(3)) == 2560 and int(v.get(4)) == 1440
    sess = load()
    env = dict(os.environ)
    env["PATH"] = str(Path("x64/Release").resolve()) + os.pathsep + env["PATH"]
    with (D / "sensor.csv").open("wb") as out, subprocess.Popen(
        ["out/pan-root/flight.exe"], env=env, stdin=subprocess.PIPE, stdout=out
    ) as p:
        for i in range(int(v.get(7))):
            if not v.grab():
                raise IOError(i)
            if i % 6:
                continue
            ok, im = v.retrieve()
            assert ok
            values = decode(sess, im[1405:1438, 32:362])
            p.stdin.write(struct.pack("<iiiid", i, *values))
            p.stdin.write(im[37:283, 48:294].tobytes())
            p.stdin.write(bytes(890 * 190))
            if i % 30 == 0:
                sm = cv.resize(im, (1280, 720), interpolation=cv.INTER_AREA)
                if not cv.imwrite(str(D / "snap" / f"{i}.jpg"), sm, [cv.IMWRITE_JPEG_QUALITY, 92]):
                    raise IOError(i)
            if i % 3000 == 0:
                print("frames", i, values, flush=True)
        p.stdin.close()
        if p.wait():
            raise RuntimeError("failed heading")
    v.release()


if __name__ == "__main__":
    run()
