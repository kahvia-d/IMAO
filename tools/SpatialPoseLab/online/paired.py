"""Matched wall-clock comparison. Decode the image pair once, alternate order each tick."""

from camera import Camera, frames, load, fields, more, cv, np, OUT, LIB, obs
from spots import RANGES


def run():
    dll = load("profile")
    cv.setNumThreads(1)
    names = fields + more
    times = [n for n in names if n.endswith("_ms") or n == "cost"]
    keep = [j for j, n in enumerate(names) if n not in times]
    ix = [names.index(n) for n in times]
    for k, ranges in RANGES.items():
        raw = np.fromfile(OUT / (k + ".obs"), dtype=obs)
        t = raw["t"] / 60
        sample = raw[np.logical_or.reduce([(t >= lo) & (t <= hi) for lo, hi in ranges])]
        cams = [Camera(dll, m) for m in ("restore", "parallel")]
        values = []
        try:
            for i, packet in enumerate(frames(k, sample)):
                pair = [None, None]
                for j in (i % 2, 1 - i % 2):
                    pair[j] = cams[j].step(*packet)
                np.testing.assert_array_equal(
                    pair[0][keep], pair[1][keep], err_msg=f"{k} {packet[0]}"
                )
                values.append(np.r_[packet[0], pair[0][ix], pair[1][ix]])
        finally:
            for cam in cams:
                cam.dispose()
        header = ["t"] + [prefix + s for prefix in ("serial_", "parallel_") for s in times]
        np.savetxt(
            LIB / f"paired-{k}.csv",
            np.array(values),
            header=",".join(header),
            delimiter=",",
            comments="",
            fmt="%.10g",
        )
        print(k, len(values), "identical", flush=True)


if __name__ == "__main__":
    run()
