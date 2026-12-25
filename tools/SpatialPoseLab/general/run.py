"""Rebuild from local videos, or replay only saved tracks. Run from repo root."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import argparse
import os
import struct
import subprocess
import sys

import numpy as np

OUT = Path("out/pose-general-1225")
MODES = ("fixed", "travel", "geometry", "adaptive", "optical", "hybrid", "visual", "guarded")
COUNT = {"Q": 4620, "C": 2760, "B": 1770, "N": 9982, "M": 2910}
CLIPS = {**COUNT, "A": 3120}
SAMPLE = 44 + 384 * 890


def prepare(k):
    import cv2 as cv

    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "field"))
    import stream

    dest = OUT / f"{k}.frames"
    if dest.exists():
        if dest.stat().st_size != CLIPS[k] * SAMPLE:
            raise IOError(f"invalid length: {dest}")
    else:
        if k in "QCBA":
            video = stream.cap(k)
            rows = stream.rows(k)
            ranges = stream.ranges[k]
        else:
            if k == "M":
                video_path = stream.src.with_name("Desktop 2026.12.25 - 10.29.35.01.mp4")
                obs = Path("out/field-102935/sensor.csv")
                ranges = [(128, 150), (238, 296), (302, 319)]
            else:
                video_path = stream.src
                obs = Path("out/field-20261225/sensor.csv")
                ranges = stream.ranges[k]
            rows = np.loadtxt(obs, delimiter=",", skiprows=1, usecols=range(6))
            video = cv.VideoCapture(str(video_path), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
        if (
            not video.isOpened()
            or (video.get(3), video.get(4)) != (2560, 1440)
            or abs(video.get(5) - 60) > 0.05
        ):
            raise ValueError(f"check local source {k}")
        lut = {int(r[0]): r[1:6] for r in rows}
        tmp = dest.with_suffix(".tmp")
        with tmp.open("wb") as f:
            for low, hi in ranges:
                video.set(1, low * 60)
                for i in range(low * 60, min(hi * 60, int(video.get(7)))):
                    if not video.grab():
                        raise IOError((k, i))
                    if i % 2:
                        continue
                    ok, im = video.retrieve()
                    if not ok or int(video.get(1)) != i + 1:
                        raise IOError((k, i))
                    g = cv.cvtColor(im[120:888, 420:2200], cv.COLOR_BGR2GRAY)
                    f.write(struct.pack("<i5d", i, *lut.get(i, [0, 0, 0, 0, -1])))
                    f.write(cv.resize(g, (890, 384), interpolation=cv.INTER_AREA).tobytes())
        video.release()
        if tmp.stat().st_size != CLIPS[k] * SAMPLE:
            raise IOError(f"unexpected sample count: {tmp}")
        tmp.replace(dest)
    a = np.memmap(dest, mode="r", dtype="u1").reshape(-1, SAMPLE)
    a[:, :44].tofile(OUT / f"{k}.obs")


def launch(source, dest, policy, tape, diag):
    if not source.is_file() or (source.suffix == ".obs" and not tape.is_file()):
        raise FileNotFoundError(f"prepare {source} and {tape}")
    if source.suffix == ".obs" and policy in ("trace", "masked"):
        raise ValueError("image extraction requires real pixels")
    env = dict(os.environ)
    env["PATH"] = str(Path("x64/Release").resolve()) + os.pathsep + env["PATH"]
    guided = policy.removeprefix("bridge-") in ("fusion", "kinetic", "rays", "consensus", "parallax")
    binary = "lab-fusion.exe" if guided else "lab.exe"
    subprocess.run([OUT / binary, source, dest, policy, tape, diag], env=env, check=True)


def replay(k, mode):
    policy = mode.removeprefix("mask-")
    fresh = mode in ("trace", "masked")
    if not fresh and policy.removeprefix("bridge-") not in MODES:
        raise ValueError(mode)
    prefix = "mask-" if mode.startswith("mask") else ""
    source = OUT / (k + (".frames" if fresh else ".obs"))
    out = OUT / f"{mode}-{k}.csv"
    launch(source, out, policy, OUT / f"{prefix}{k}.lk", OUT / f"{mode}-{k}.diag")
    with out.open() as f:
        if sum(1 for line in f) != CLIPS[k] + 1:
            raise ValueError(out)
    print(k, mode, flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--prepare", action="store_true")
    p.add_argument("--jobs", type=int, default=3)
    p.add_argument("--keys", default="NQMCB")
    p.add_argument("modes", nargs="*")
    args = p.parse_args()
    if not set(args.keys) <= set(CLIPS) or len(set(args.keys)) != len(args.keys):
        raise ValueError(args.keys)

    def process(k):
        if args.prepare:
            prepare(k)
        for mode in args.modes:
            replay(k, mode)

    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        list(pool.map(process, args.keys))


if __name__ == "__main__":
    main()
