"""Control for bounding-box influence. Only use measurements above row 320 of 720.
Identical settings to auto-21. No annotations or box position enter this mask.
"""

from windows import D, csv, np, extra, samples, file
from estimate import prepare, hud
from fit import optimize
from concurrent.futures import ThreadPoolExecutor


def run(job):
    k, t, _ = job
    m = "f" if hud()[k, t] >= 0 else "g"
    try:
        tr, cam, arm, sigma, speed, base, fresh = prepare(k, t, m, 21, True, True, upper=True)
        estimates, sd, n, span, uv = optimize(tr, cam, arm, sigma)
    except ValueError as exc:
        if str(exc) not in ["few tracks", "missing heading", "few headings", "missing XYZ"]:
            raise
        return [k, t, m, str(exc), *([np.nan] * 21)]
    c = estimates[0]
    assert (uv[:, 1] < 320).all()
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
        0,
        np.ptp(cam[:, 0]) * 180 / np.pi,
    ]


if __name__ == "__main__":
    jobs = list(dict.fromkeys(samples() + extra()))
    with (D / "upper-21.csv").open("w", newline="") as fp:
        w = csv.writer(fp)
        w.writerow(
            "key t mode status x y z h slope k off speed fresh ax ay az yaw pitch focal sd n width height ms turn".split()
        )
        with ThreadPoolExecutor(3) as pool:
            w.writerows(pool.map(run, jobs))
