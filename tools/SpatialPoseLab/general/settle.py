"""Separate the effects of position filtering and compass corrections.

Offline display-only hypotheses. Never alter coordinates, confidence or timestamps.
"""

import argparse
import numpy as np
from run import OUT, CLIPS

SOURCE = "pool-coast-stable-glide-burst"


def wrap(x):
    return (x + 180) % 360 - 180


def smooth(a, mode):
    r = a.copy().view(np.recarray)
    pos = None
    heading = -1.0
    last = -9999
    vel = np.zeros(3)
    angular = 0.0
    for i, row in enumerate(a):
        if i == 0 or row.t - a.t[i - 1] != 2:
            heading = -1.0
            pos = None
        if row.h >= 0:
            heading = row.h
            last = row.t
        if not row.eligible or row.follow == -999 or row.age > 0.2 or heading < 0 or row.t - last > 6:
            pos = None
            continue
        current = np.array([row.x + row.sx, row.y + row.sy, row.z + row.sz])
        az = heading + row.dh
        if pos is not None:
            dt = (row.t - a.t[i - 1]) / 60
            pred = pos + vel * dt
            innovation = current - pred
            if row.speed < 16 and np.linalg.norm(innovation) < 1.8 and abs(row.ofov - a.ofov[i - 1]) < 1.0:
                # Alpha-beta predictor for the current display time.
                vel += 0.085 * innovation / dt
                delta = np.clip(-0.56 * innovation, -0.68, 0.68)
                if "pivot" in mode:
                    current += delta
                    r.sx[i] += delta[0]
                    r.sy[i] += delta[1]
                    r.sz[i] += delta[2]
            else:
                vel[:] = 0
            if "compass" in mode and row.inliers >= 30 and row.spread > 340:
                # Never extend an expired orientation or interpolate using future headings.
                error = wrap(angular + row.rot - az)
                if abs(error) < 5.0 and abs(row.rot) < 6.0:
                    corrected = np.clip(0.48 * error, -1.2, 1.2)
                    az += corrected
                    r.dh[i] += corrected
            # Extrapolation control. Never feed the extrapolated point back.
            if "lead" in mode and row.speed < 16 and np.linalg.norm(innovation) < 1.8:
                delta = np.clip(vel / 30.0, -0.38, 0.38)
                r.sx[i] += delta[0]
                r.sy[i] += delta[1]
                r.sz[i] += delta[2]
            if (
                "look" in mode
                and row.inliers >= 32
                and row.spread > 340
                and row.rot * a.rot[i - 1] > 0
                and abs(row.rot) > 0.32
            ):
                r.dh[i] += np.clip(row.rot * 0.5, -1.0, 1.0)
        else:
            vel[:] = 0
        pos = current
        angular = az
    return r


def write(tag, k, a):
    path = OUT / f"{tag}-{k}.csv"
    np.savetxt(
        path,
        np.stack([a[f] for f in a.dtype.names], axis=1),
        header=",".join(a.dtype.names),
        comments="",
        delimiter=",",
        fmt="%.12g",
    )


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="QCBNM")
    p.add_argument("--mask", action="store_true")
    a = p.parse_args()
    if not set(a.keys) <= set(CLIPS):
        p.error("invalid clip")
    prefix = "mask-" if a.mask else ""
    for k in a.keys:
        raw = np.genfromtxt(OUT / f"{prefix}{SOURCE}-{k}.csv", names=True, delimiter=",").view(np.recarray)
        for mode in [
            "pivot",
            "compass",
            "pivot-compass",
            "pivot-compass-lead",
            "pivot-compass-look",
            "pivot-compass-lead-look",
        ]:
            write(prefix + "ease-" + mode, k, smooth(raw, mode))
