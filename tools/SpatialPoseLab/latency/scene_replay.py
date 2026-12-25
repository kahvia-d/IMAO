"""Replay predecoded 30 Hz frames against the native preview. No annotations in estimator input."""

import argparse
import json
from contextlib import nullcontext
import os
import struct
import subprocess
from pathlib import Path

from grade import extra, target, references
from measure import GOALS, pixel
from engine import RANGES, LAB, OUT, front, cv, np, obs


def inputs(k, archive):
    sample = np.fromfile((archive or OUT) / (k + ".obs"), dtype=obs)
    if k == "A":
        return sample
    t = sample["t"] / 60
    return sample[np.logical_or.reduce([(t >= lo) & (t <= hi) for lo, hi in RANGES[k]])]


def archived_frames(archive, k, keep):
    # The remux starts at the preceding keyframe. Use the exact original frame
    # numbers in the manifest, never rounded timestamps or the clip filename.
    clips = json.loads((archive / "index.json").read_text(encoding="utf-8"))[k]["clips"]
    capture = None
    clip = None
    try:
        for tick, s in keep:
            tick = int(tick)
            if not clip or tick >= clip["end"]:
                if capture is not None:
                    capture.release()
                clip = next((c for c in clips if c["first"] <= tick < c["end"]), None)
                if clip is None:
                    raise ValueError(f"No archived frame for {k} at {tick}")
                capture = cv.VideoCapture(str(archive / clip["file"]), cv.CAP_FFMPEG, [cv.CAP_PROP_N_THREADS, 4])
                if (not capture.isOpened() or capture.get(cv.CAP_PROP_FRAME_COUNT) != clip["end"] - clip["first"]
                        or abs(capture.get(cv.CAP_PROP_FPS) - 60) > .04):
                    raise IOError(clip["file"])
                index = clip["first"]
            while index < tick:
                if not capture.grab():
                    raise EOFError((k, index))
                index += 1
            ok, frame = capture.read()
            if index != tick or not ok or frame.shape != (1440, 2560, 3):
                raise IOError((k, tick))
            index += 1
            yield tick, s, frame
    finally:
        if capture is not None:
            capture.release()


def prepare(k, save_fan, archive):
    keep = inputs(k, archive)
    frames = archived_frames(archive, k, keep) if archive else (
        (tick, s, batch[-1][1]) for tick, s, batch, _ in front.frames(k, keep)
    )
    rings = (LAB / (k + ".ring")).open("wb") if save_fan else nullcontext()
    with (LAB / (k + ".scene")).open("wb") as f, rings as out:
        for tick, s, frame in frames:
            if out is not None:
                out.write(frame[37:283, 48:294].tobytes())
            gray = cv.cvtColor(frame, cv.COLOR_BGR2GRAY)
            f.write(struct.pack("<i5d", tick, *s))
            f.write(cv.resize(gray[120:888, 420:2200], (890, 384), interpolation=cv.INTER_AREA))
            f.write(cv.resize(gray, (960, 540), interpolation=cv.INTER_AREA))


def project(rows, tick, goal):
    if "worker" not in rows.dtype.names:
        return target(rows, tick, goal)
    # A fan replay has already checked age and propagated the angle.
    # Never extend missing observations by a second hold interval.
    i = np.searchsorted(rows.t, tick, side="right") - 1
    if i >= 0 and tick - rows.t[i] <= 2:
        return pixel(rows[i], GOALS[goal], rows.h[i])


def report(k, name, rows):
    costs = np.percentile(rows.cost, [50, 90, 99]).round(2)
    print(k, name, len(rows), "P50/90/99", costs,
          "long", sum(rows.cost > 33.33), "patch,turn,lift,relock,expired,dropped",
          [int(sum(rows[f])) for f in ("patches", "turns", "lifts", "restored", "expired", "dropped")],
          "lag", rows.lag.max(), flush=True)
    if k == "A":
        points = [(project(rows, t, g), xy) for g, t, xy in references(k)]
        return {"ground": [np.nan if p is None else float(np.linalg.norm(p - xy)) for p, xy in points]}
    goal = "field" if k == "N" else "slope"
    result = {}
    for phase in (["grass"] if k == "M" else ["check", "adjacent"]):
        for t, kind, xy in extra(phase):
            pt = project(rows, t, goal)
            result.setdefault(kind, []).append(np.nan if pt is None else float(np.linalg.norm(pt - xy)))
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--prepare", action="store_true")
    parser.add_argument("--archive", type=Path, help="Local clip archive with index.json and .obs files")
    parser.add_argument("--read", action="store_true")
    parser.add_argument("--ground", action="store_true")
    parser.add_argument("--runtime", type=Path, default=Path("x64/Release"))
    parser.add_argument("--exe", type=Path, default=Path("out/build/direction-release/IMaoSceneReplay.exe"))
    parser.add_argument("modes", nargs="+", choices=["baseline", "scene", "masked-baseline", "masked", "fan"])
    args = parser.parse_args()
    clips = ["A"] if args.ground else list(RANGES)
    os.environ["PATH"] = str(args.runtime.resolve()) + os.pathsep + os.environ["PATH"]
    cv.setNumThreads(1)
    if args.prepare:
        for k in clips:
            prepare(k, "fan" in args.modes, args.archive)
    for mode in args.modes:
        data = {}
        for k in clips:
            dst = LAB / f"preview-{mode}-{k}.txt"
            if not args.read:
                cmd = [args.exe, LAB / (k + ".scene"), mode]
                if mode == "fan":
                    cmd.append(LAB / (k + ".ring"))
                with dst.open("w") as result:
                    subprocess.run(cmd, stdout=result, check=True, timeout=240)
            rows = np.genfromtxt(dst, names=True).view(np.recarray)
            expected = inputs(k, args.archive)["t"]
            np.testing.assert_array_equal(rows.t, expected)
            assert np.isfinite(rows.view("d")).all() and rows.lag.max() <= 240.001
            for kind, errors in report(k, mode, rows).items():
                data.setdefault(kind, []).extend(errors)
        data["total"] = sum(data.values(), [])
        for kind, errors in data.items():
            e = np.array(errors)
            print(mode, kind, "n / visible / hit / median", len(e), sum(np.isfinite(e)), sum(e < 100),
                  round(np.nanmedian(e), 2) if np.isfinite(e).any() else "-", flush=True)


if __name__ == "__main__":
    main()
