"""Exploratory CPU ablation. Timing excludes the archived LK tracks and HUD OCR."""

import time
from windows import D, csv, np, extra, samples
from estimate import prepare, hud
from fit import optimize


def run(job):
    k, t, _ = job
    m = "f" if hud()[k, t] >= 0 else "g"
    try:
        tr, cam, arm, sigma, speed, base, fresh = prepare(k, t, m, 21, True, True)
        then = time.perf_counter()
        sub = [0, 1, 2, 4, 7, 10, 13, 16, 20]
        tr = tr[sub]
        # Prefer tracks seen in the current image but retain some older long tracks.
        valid = np.isfinite(tr[:, :, 0])
        priority = valid.sum(axis=0) + valid[0] * 3
        idx = np.argsort(-priority - np.random.default_rng(13).random(len(priority)) * 3)[:85]
        estimates, sd, n, span, uv = optimize(tr[:, idx], cam[sub], arm[sub], sigma[sub])
        ms = 1000 * (time.perf_counter() - then)
    except ValueError as exc:
        if str(exc) not in ["few tracks", "missing heading", "few headings", "missing XYZ"]:
            raise
        return [k, t, m, str(exc), *([np.nan] * 21)]
    c = estimates[0]
    return [
        k,
        t,
        m,
        "fit",
        *cam[0, 2:5],
        np.degrees(cam[0, 0]) % 360,
        base,
        np.exp(cam[0, 5]),
        arm[0, 0],
        speed,
        int(fresh),
        *c[2:5],
        np.degrees(c[0]) % 360,
        np.degrees(c[1]),
        np.exp(c[5]),
        sd,
        n,
        *span,
        ms,
        np.ptp(cam[:, 0]) * 180 / np.pi,
    ]


if __name__ == "__main__":
    jobs = list(dict.fromkeys(samples() + extra()))
    with (D / "reduced.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(
            "key t mode status x y z h slope k off speed fresh ax ay az yaw pitch focal sd n width height ms turn".split()
        )
        w.writerows(map(run, jobs))
