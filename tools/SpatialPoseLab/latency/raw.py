"""Read original frames once. The native central lane sees no auxiliary attitude.
The two auxiliary lanes use measured work times and simulated release deadlines.
"""

from engine import *
import camera as front


class Raw(front.Camera):
    def turn(self, a, t):
        for j in range(t - 6, t + 1):
            self.image(j)

        def solve(j):
            p, q = per.matches(self.image(j - 1), self.image(j))
            return per.solve(p, q), p, q

        pairs = list(self.pool.map(solve, range(t - 5, t + 1)))
        z = np.array([r[0] for r in pairs])
        turn = rays.turns(a, {t: z}, "both")
        self.stats[7] = turn[-1]
        if turn[-1] == -999:
            return -999.0
        start = perf_counter()
        reg = np.stack(list(self.pool.map(lambda w: regions(w[1], w[2]), pairs)))
        sides = corroborate(a, reg)
        proof = evidence(a, z, sides)
        self.proof = (*proof, 1000 * (perf_counter() - start))
        if abs(drift.speed(a, len(a) - 1)) >= 4:
            stored = {}
            for j in drift.history(a, len(a) - 1):
                b = int(a.t[j])
                keys = list(range(b - 6, b + 1, 2))
                if not all(k in self.images for k in keys):
                    return turn[-1]
                for k in keys:
                    self.image(k)
                stored[b] = np.array(
                    list(
                        self.pool.map(
                            lambda k: per.solve(*per.matches(self.image(k - 2), self.image(k))),
                            keys[1:],
                        )
                    )
                )
            turn = drift.correct(a, turn, {t: z}, stored, True)
            self.stats[8] = turn[-1] - self.stats[7]
        return turn[-1]


class Irregular(Raw):
    """Use elapsed times rather than frame counts when actual samples are absent."""

    def reset(self):
        super().reset()
        self.prev_panel = None
        self.periphery = {}

    def lift_pairs(self, a, t):
        keys = np.flatnonzero(a.h >= 0)
        j = keys[-1]
        past = []
        for i in reversed(keys[:-1]):
            if t - a.t[i] > 36 or a.t[j] - a.t[i] > 12 or a.age[i] > 0.200001:
                break
            if (
                a.x[i] != a.x[-1]
                or a.y[i] != a.y[-1]
                or abs((a.h[i] - a.h[-1] + 180) % 360 - 180) > 0.32
            ):
                break
            past.append(i)
            j = i
        pairs = []
        for i in reversed(past):
            gap = t - a.t[i]
            dz = a.z[-1] - a.z[i]
            if gap < 12 or abs(dz) < 1 or abs(dz) > 22 * gap / 60 + 2:
                continue
            if np.min(np.diff(a.z[keys[keys >= i]]) * np.sign(dz)) < 0:
                continue
            pairs.append((int(a.t[i]), dz))
        return pairs

    def bridge(self, ptr, marks, n):
        if super().bridge(ptr, marks, n):
            return 1
        try:
            v = np.ctypeslib.as_array(ptr, shape=(22,))
            t = int(v[0])
            start = perf_counter()
            if (
                self.prev_panel is not None
                and t - self.prev_panel[0] == 4
                and v[11] <= 17
                and max(v[10], v[14]) <= 42
            ):
                shift = front.recover.locate(
                    front.patches.patches(self.prev_panel[1]), front.patches.patches(self.panels[t])
                )
                val = front.recover.recover(shift, 0.0, v)
                self.stats[10] = val - v[6]
                self.stats[9] = 1000 * (perf_counter() - start)
                v[6] = self.previous = val
            self.prev_panel = t, self.panels[t]
            self.stats[2] += 1000 * (perf_counter() - start)
            self.periphery.update({j: self.images[j] for j in (t - 1, t) if j in self.images})
            self.periphery = {j: u for j, u in self.periphery.items() if t - j <= 12}
            if v[20] == -999 and v[5] >= 0 and v[11] < 16:
                begin = perf_counter()
                a = self.records()
                keys = np.flatnonzero(a.h >= 0)
                if len(keys) > 1:
                    i = keys[-2]
                    h = (a.h[-1] - a.h[i] + 180) % 360 - 180
                    if (
                        abs(h) >= 3.5
                        and 6 <= t - a.t[i] <= 12
                        and (t - a.t[i] != 6 or len(a) - 1 - i != 3)
                    ):
                        val = self.partial(a, i, h, t)
                        if val is not None:
                            v[20] = val
                            v[21] = -999.0
                self.stats[3] += 1000 * (perf_counter() - begin)
            return 0
        except BaseException as exc:
            self.error = exc
            return 1

    def partial(self, a, i, delta, t):
        times = sorted(j for j in self.periphery if j >= a.t[i])
        if len(times) < 5 or times[0] != a.t[i] or max(np.diff(times)) > 3:
            return
        images = [contrast(self.periphery[j]) for j in times]
        z = np.array(
            list(self.pool.map(lambda q: per.solve(*per.matches(*q)), zip(images, images[1:])))
        )
        # A multi-frame interval contributes one measured rotation, never
        # multiple duplicate votes. Scale the lateral term by actual duration.
        prior = np.searchsorted(a.t, t - 18, side="right") - 1
        right = 0.0
        if prior >= 0 and a.x[prior] != 0 and a.x[-1] != 0:
            dt = (t - a.t[prior]) / 60 + a.age[prior] - a.age[-1]
            if 0.14 < dt < 0.5:
                theta = np.radians(a.h[-1] - 0.5 * delta)
                right = np.clip(
                    (
                        (a.x[-1] - a.x[prior]) * np.cos(theta)
                        + (a.y[-1] - a.y[prior]) * np.sin(theta)
                    )
                    / dt,
                    -14,
                    14,
                )
        z[:, 6] += np.degrees(right / 6000) * (np.diff(times) - 1)
        z[:, 8] /= np.diff(times)
        val = rays.sweep(z, delta, right, 100)
        if val is not None and abs(val) > 38:
            return val


def short(k, label, control=False, stop=None):
    sample = np.fromfile(OUT / f"{k}.obs", dtype=obs)
    t = sample["t"] / 60
    inputs = sample[np.logical_or.reduce([(t >= lo) & (t <= hi) for lo, hi in RANGES[k]])]
    if stop:
        inputs = inputs[:stop]
    api = bind()
    cam = (Irregular if label in ["adapt", "holes"] else Raw)(api, "parallel")
    variants = Variants(
        api, ["base", "spatial", "time", "union", "open"] if control else list(policies)
    )
    duration = []
    start = perf_counter()
    previous = -100
    try:
        for tick, sensor, batch, decode in front.frames(k, inputs):
            if label in ("skip", "adapt") and len(batch) == 2 and (tick // 2) % 5 == 1:
                continue
            if label in ("gap", "holes") and len(batch) == 2 and (tick // 2) % 60 in [42, 43, 44]:
                continue
            if label in ("wide", "arcs"):
                for _, im in batch:
                    if label == "wide":
                        im[310:888, 560:908] = 0
                        im[310:888, 1640:2000] = 0
                    else:
                        im[524:912, 752:856] = 0
                        im[524:912, 1704:1808] = 0
            # A missing image cannot be silently treated as a contiguous pair.
            if 2 < tick - previous <= 15:
                cam.yaw = 0.0
                cam.last_h = -100
                cam.previous = 0.0
            previous = tick
            cam.proof = (False, False, 0.0, 0.0, 0.0)
            api.prepare(control, None, 0)
            row = cam.step(tick, sensor, batch, decode)
            timer = perf_counter()
            variants.push(row, cam.proof, row[54:57])
            duration.append((perf_counter() - timer) * 1000)
    finally:
        variants.close()
        cam.dispose()
    key = ("ctrl-" if control else "") + label
    if stop:
        key = "cut-" + key
    variants.save(key, k)
    print(
        key,
        k,
        len(duration),
        round(perf_counter() - start, 1),
        "all filter calls ms",
        np.percentile(duration, [50, 95]).round(3),
        flush=True,
    )


if __name__ == "__main__":
    cv.setNumThreads(1)
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="MN")
    p.add_argument("--control", action="store_true")
    p.add_argument("--stop", type=int)
    p.add_argument(
        "labels", nargs="+", choices=["clear", "wide", "arcs", "skip", "gap", "adapt", "holes"]
    )
    args = p.parse_args()
    if not set(args.keys) <= set(RANGES):
        p.error("unknown keys")
    for k in args.keys:
        for label in args.labels:
            short(k, label, args.control, args.stop)
