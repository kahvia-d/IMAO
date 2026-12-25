"""Reintegrate late measurements against a causal stream of central-camera fits."""

from witness import *
import camera as front
import ctypes as c
import struct
from spots import RANGES
from collections import deque
from camera import fields, more, obs
import math

tags = "filtered permitted reason lag replayed basePitch ageConfirm ageFlow ageCompass disagreement decision liftUsed rawTilt reset".split()
details = "sides halves diffHalves yawRate costExtra shortWait turnWait liftWait".split()
policies = {
    "base": 0,
    "spatial": 1,
    "time": 2,
    "union": 3,
    "open": 4,
    "noaux": 0,
    "wait": 5,
    "one": 5,
    "two": 5,
    "four": 5,
    "six": 5,
    "eight": 5,
    "burst": 5,
    "lost": 5,
    "queue": 5,
    "split": 5,
    "deadline": 5,
    "hold": 6,
    "hold4": 6,
    "hold6": 6,
    "holdLost": 6,
    "holdBurst": 6,
}


def bind():
    front.LIB = LAB
    api = front.load("lag4")

    def use(n, r, *args):
        f = getattr(api, n)
        f.restype = r
        f.argtypes = list(args)

    use("prepare", None, c.c_int, c.c_void_p, c.c_int)
    use("createFilter", c.c_void_p, c.c_int)
    use("freeFilter", None, c.c_void_p)
    use("consume", c.c_int, c.c_void_p, c.c_void_p, c.c_void_p)
    use("deliver", c.c_int, c.c_void_p, c.c_int, c.c_int, c.c_void_p)
    return api


def evidence(a, z, s):
    left, right = s[:5], s[5:]

    def strong(b):
        angle, n, mad, width, yaw = b
        return n >= 3 and mad < 2 and width < 10 and 0.45 < yaw < 1.65

    regions = strong(left) and strong(right) and abs(left[0] - right[0]) <= 5
    delta = (a.h[-1] - a.h[-4] + 180) % 360 - 180
    sign = np.sign(delta)
    v = 0.0
    if (
        len(a) >= 10
        and a.x[-10]
        and a.t[-1] - a.t[-10] == 18
        and not any(belief.breaks(a[-10:])[1:])
    ):
        dt = 0.3 + a.age[-10] - a.age[-1]
        if dt > 0.14:
            h = np.radians(a.h[-1] - delta * 0.5)
            v = np.clip(
                ((a.x[-1] - a.x[-10]) * np.cos(h) + (a.y[-1] - a.y[-10]) * np.sin(h)) / dt,
                -14.0,
                14.0,
            )
    dp, yaw, _, n, w, h, u, r, div, tot = z.T
    ok = (
        (yaw * sign > 0.4)
        & (n >= 30)
        & (n >= 0.20 * tot)
        & (w > 420)
        & (h > 90)
        & (abs(div) < 0.52)
    )
    pitch = np.degrees(np.arctan2(sign * r * 0.937, -sign * (u + np.degrees(v / 6000))))
    angle = pitch + 1.06 * (np.cumsum(dp[::-1])[::-1] - 0.5 * dp)
    ratio = yaw[ok].sum() / delta
    early, late = angle[:3][ok[:3]], angle[3:][ok[3:]]
    diff = abs(np.median(early) - np.median(late)) if min(len(early), len(late)) >= 2 else 999
    consensus = (
        diff < 5 and 0.68 < ratio < 1.38 and np.ptp(angle[ok]) < 9 and np.count_nonzero(ok) >= 5
    )
    return (regions, consensus, diff, ratio)


class Timeline:
    def __init__(self):
        self.end = [0.0, 0.0]
        self.previous = -100
        self.count = 0

    def plan(self, t, short, turn, lift, heading, mode):
        if t - self.previous > 13:
            self.end = [0.0, 0.0]
            self.count = 0
        self.previous = t
        self.count += 1
        if mode == "noaux":
            return [-1, -1, -1]
        fixed = {"one": 1, "two": 2, "four": 4, "six": 6, "eight": 8, "hold4": 4, "hold6": 6}
        if mode in fixed:
            return [fixed[mode], fixed[mode], fixed[mode] if heading else -1]
        if mode not in (
            "burst",
            "lost",
            "queue",
            "split",
            "deadline",
            "hold",
            "holdLost",
            "holdBurst",
        ):
            return [0, 0, 0]
        # Simulate one serialized worker or two separate lanes. Consume
        # completion only on the first capture tick at or after arrival.
        start = t * 1000 / 60

        def send(j, d):
            if d < 0.5:
                return max(0, int(math.ceil((self.end[j] - start) * 0.03)))
            if mode in ("lost", "holdLost") and self.count % 5 == 0:
                return -1
            if mode in ("burst", "holdBurst") and (self.count % 30) < 6:
                return -1
            at = max(start, self.end[j])
            finish = at + d
            if mode == "deadline" and finish - start > 200:
                return -1
            self.end[j] = finish
            return int(math.ceil((finish - start) * 0.03))

        s = send(0, short)
        b = send(int(mode != "queue"), turn + lift)
        return [s, b, b if heading else -1]


class Variants:
    def __init__(self, api, labels):
        self.api = api
        self.states = {key: api.createFilter(policies[key]) for key in labels}
        if not all(self.states.values()):
            raise RuntimeError("native filter allocation failed")
        self.schedule = {key: Timeline() for key in labels}
        self.saved = {key: [] for key in labels}

    def push(self, row, proof, clock):
        for mode, f in self.states.items():
            times = self.schedule[mode].plan(row[0], *clock, row[5] >= 0, mode)
            params = np.array([*times, *proof[:2]], dtype="d")
            out = np.empty(len(tags))
            if self.api.consume(f, params.ctypes.data, out.ctypes.data):
                raise RuntimeError("filter error")
            self.saved[mode].append([*row, *out, *proof, *times])

    def close(self):
        for p in self.states.values():
            self.api.freeFilter(p)

    def save(self, label, k):
        names = fields + more + tags + details
        for mode, rows in self.saved.items():
            x = np.array(rows)
            if not np.isfinite(x).all() or x.shape[1] != len(names):
                raise ValueError("invalid replay output")
            # Keep position and camera adjustment from the current frame only.
            x[:, names.index("follow")] = x[:, names.index("filtered")]
            x[:, names.index("eligible")] = x[:, names.index("permitted")]
            np.save(LAB / f"{label}-{mode}-{k}.npy", x)
        (LAB / "columns.txt").write_text(",".join(names))


def readout(label, mode, k):
    a = np.load(LAB / f"{label}-{mode}-{k}.npy")
    names = (LAB / "columns.txt").read_text().split(",")
    return a.view(np.dtype([(s, "<f8") for s in names])).reshape(-1).view(np.recarray)


class Stored:
    # Frozen front end for full-clip sensitivity tests. Consume optical packets
    # at their original timestamps only, never the saved pose or any target.
    def __init__(self, k, api, control):
        self.api = api
        self.ctx = api.openStream(1)
        if not self.ctx:
            raise RuntimeError("openStream")
        self.callback = front.CALLBACK(self.bridge)
        self.raw = np.memmap(OUT / f"{k}.lk", dtype="u1", mode="r")
        self.start = 0
        self.panel = np.zeros((384, 890), "u1")
        self.control = control
        self.yaw = 0.0
        self.last = -100
        self.prev = -100
        self.error = None

    def bridge(self, p, marks, n):
        try:
            v = np.ctypeslib.as_array(p, shape=(22,))
            r = self.row
            if abs(v[0] - r.t) > 0.001:
                raise ValueError("clock mismatch")
            if r.t - self.prev > 13:
                self.last = -100
                self.yaw = 0.0
            self.prev = r.t
            if v[5] >= 0:
                self.last = r.t
                self.yaw = 0.0
            elif v[10] >= 12 and v[9] >= 260 and r.t - self.last <= 6:
                self.yaw += v[7]
                if 0.36 <= abs(self.yaw) <= 22 and r.t - self.last <= 4:
                    v[19] = self.yaw
            else:
                self.last = -100
                self.yaw = 0.0
            if r.patch_delta or r.burst_delta:
                v[6] = r.tilt
            v[20], v[21] = r.ray, r.vertical
            return 0
        except BaseException as e:
            self.error = e
            return 1

    def step(self, r, sensor):
        self.row = r
        _, p, m, _ = struct.unpack_from("<qIII", self.raw, self.start)
        count = 20 + 16 * p + 12 * m
        if self.start + count > len(self.raw):
            raise IOError("truncated optical cache")
        self.api.prepare(self.control, self.raw.ctypes.data + self.start, count)
        self.start += count
        out = np.empty(len(fields))
        s = np.require(sensor, dtype="d", requirements=["C", "A"])
        if self.api.frame(
            self.ctx,
            int(r.t),
            s.ctypes.data,
            self.panel.ctypes.data,
            out.ctypes.data,
            self.callback,
        ):
            if self.error:
                raise self.error
            raise RuntimeError(r.t)
        tail = np.array([r[n] for n in more])
        return np.concatenate((out, tail))


def full(k, control, limit=None):
    cv.setNumThreads(1)
    api = bind()
    samples = np.fromfile(OUT / f"{k}.obs", dtype=obs)
    x = belief.table(OUT / f"live-restore-{k}.csv")
    sides = np.load(LAB / f"eyes-{k}.npy")
    np.testing.assert_array_equal(x.t, samples["t"])
    np.testing.assert_array_equal(x.t, sides[:, 0])
    bank = {
        int(g[-1, 0]): g[:, 1:]
        for g in np.loadtxt(OUT / f"live-restore-{k}.sweep").reshape(-1, 6, 11)
    }
    label = "matched" if control else "primary"
    runner = Stored(k, api, control)
    variants = Variants(api, ["base", "wait"] if control else list(policies))
    try:
        for i, r in enumerate(x[:limit]):
            row = runner.step(r, samples[i][1])
            proof = (
                (False, False, 0.0, 0.0)
                if r.ray == -999
                else evidence(x[max(0, i - 31) : i + 1], bank[r.t], sides[i, 1:])
            )
            # Use recorded costs of the previous serial extraction as the
            # conservative load profile on full clips. Short trials time real workers.
            variants.push(row, (*proof, 0.0), [r.short_ms, r.sweep_ms, r.lift_ms])
        if not limit and runner.start != len(runner.raw):
            raise IOError("unused track data")
    finally:
        variants.close()
        api.closeStream(runner.ctx)
    if limit:
        label = "prefix-" + label
    variants.save(label, k)
    actual = readout(label, "base", k)
    ref = x[:limit]
    print(
        label,
        k,
        len(actual),
        int(sum(abs(actual.follow - ref.follow) > 0.01)),
        np.round(np.max(abs(actual.follow - ref.follow)), 4),
        int(sum(actual.eligible != ref.eligible)),
        flush=True,
    )


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="MBQCAN")
    p.add_argument("--control", action="store_true")
    p.add_argument("--limit", type=int)
    args = p.parse_args()
    if not set(args.keys) <= set(CLIPS):
        p.error("invalid keys")
    for k in args.keys:
        full(k, args.control, args.limit)
