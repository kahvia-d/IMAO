"""Short cold starts. Use equal frame ranges for both estimators."""

import argparse
import numpy as np
from camera import obs, OUT, Camera, cv, load, frames, fields, more

RANGES = {"N": [(30, 39), (137, 145), (220, 227), (261, 267)], "M": [(283, 289)]}


def run(k, mode, name, lib):
    dll = load(lib)
    sample = np.fromfile(OUT / (k + ".obs"), dtype=obs)
    t = sample["t"] / 60
    inputs = sample[np.logical_or.reduce([(t >= lo) & (t <= hi) for lo, hi in RANGES[k]])]
    cam = Camera(dll, "parallel" if mode in ("occluded", "arcs") else mode)
    saved = []
    try:
        for packet in frames(k, inputs):
            if mode == "arcs":
                # Restrict the intervention to the two dial arcs and icons.
                for _, image in packet[2]:
                    image[524:912, 752:856] = 0
                    image[524:912, 1704:1808] = 0
            if mode == "occluded":
                # Blank both panel regions in the source video, before either
                # image path. Include every intermediate 60 Hz observation.
                for _, image in packet[2]:
                    image[310:888, 560:908] = 0
                    image[310:888, 1640:2000] = 0
            saved.append(cam.step(*packet))
    finally:
        cam.dispose()
    a = np.array(saved)
    path = OUT / f"spot-{name}-{k}.csv"
    np.savetxt(path, a, delimiter=",", header=",".join(fields + more), comments="", fmt="%.10g")
    print(
        k, mode, len(a), np.round(np.percentile(a[:, 22] - a[:, 51], [50, 90, 99]), 2), flush=True
    )


if __name__ == "__main__":
    opt = argparse.ArgumentParser()
    opt.add_argument("--lib", default="profile")
    opt.add_argument(
        "modes",
        nargs="+",
        choices=["lean", "restore", "full", "balanced", "parallel", "occluded", "arcs"],
    )
    args = opt.parse_args()
    cv.setNumThreads(1)
    for m in args.modes:
        for k in RANGES:
            run(k, m, m, args.lib)
