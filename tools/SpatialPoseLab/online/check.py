"""Replay video prefixes independently. No research pose or annotation is an input."""

from camera import Camera, load, OUT, obs, CLIPS, fields, more, frames, np, cv, belief


def check(dll, k, short=False):
    source = np.fromfile(OUT / (k + ".obs"), dtype=obs)
    a = belief.table(OUT / f"live-restore-{k}.csv")
    b = belief.table(OUT / f"ray-shear-{k}.csv")
    if len(a) != CLIPS[k]:
        raise ValueError(k)
    np.testing.assert_array_equal(a.t, source["t"])
    for name in "t x y z age h".split():
        np.testing.assert_allclose(a[name], b[name], rtol=0, atol=0.0001)
    if np.any(a.steep != 0) or np.any(a.boost != -1):
        raise ValueError(k + " instrument")
    if np.any((a.samples < 8) & (a.medianZ != 0)):
        raise ValueError(k + " depth support")
    if np.any((a.nearZ > a.medianZ) | (a.medianZ > a.farZ)):
        raise ValueError(k + " depth order")
    if np.any((a.ray != -999) & (a.vertical != -999)):
        raise ValueError(k + " turn and lift")
    gaps = np.r_[0, 1 + np.flatnonzero(np.diff(a.t) > 2)]
    columns = fields + more
    keep = [n for n in columns if not n.endswith("_ms") and n != "cost"]
    if not short:
        # Independent suffix at each genuine reset. A shorter read must not
        # depend on data after its last image, or on the preceding clip.
        for j in gaps:
            cam = Camera(dll, "restore")
            end = min(len(a), j + 33)
            try:
                w = np.vstack([cam.step(*packet) for packet in frames(k, source[j:end])])
            finally:
                cam.dispose()
            for n in keep:
                np.testing.assert_allclose(
                    a[n][j:end],
                    w[:, columns.index(n)],
                    rtol=2.0e-6,
                    atol=2.0e-5,
                    err_msg=f"{k} {j} {n}",
                )
    print(
        k,
        len(a),
        len(gaps),
        "cuts",
        sum(a.ray != -999),
        "turns",
        sum(a.vertical != -999),
        "lift ticks",
        flush=True,
    )


if __name__ == "__main__":
    import argparse

    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBMA")
    p.add_argument("--quick", action="store_true")
    args = p.parse_args()
    cv.setNumThreads(1)
    if not set(args.keys) <= set(CLIPS):
        p.error("invalid keys")
    dll = load("profile")
    for k in args.keys:
        check(dll, k, args.quick)
