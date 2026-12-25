"""One-pass camera experiment. No labels, recorded fits, cached flow or second pass."""

from pathlib import Path
import os, sys, ctypes as c
from concurrent.futures import ThreadPoolExecutor
from collections import deque
from time import perf_counter
import cv2 as cv
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent / "general"), str(HERE.parent / "field")]
import recover, patches
import peripheral as per, rays, elevation, drift, belief, burst
from bench_rays import contrast
from run import OUT, CLIPS

LIB = Path("out/pose-online-1225")
CALLBACK = c.CFUNCTYPE(c.c_int, c.POINTER(c.c_double), c.c_void_p, c.c_int)
mark = np.dtype([("id", "<u4"), ("uv", "<f4", (2,))])
obs = np.dtype([("t", "<i4"), ("s", "<f8", (5,))])
fields = "t x y z age h source ofov ooff boost steep pitch sigma turn dist count bias dx dy dz err aligned cost tilt rot angle spread inliers slope speed mismatch follow sx sy sz dh east south eligible flow_ms bundle_ms lens_ms extra_ms nearZ medianZ farZ samples ray vertical arm observability profile_ms".split()
signals = "t x y z age h tilt rot angle spread inliers speed follow ofov n dilation vx vy vz yaw turn lift".split()
dtype = np.dtype([(s, "<f8") for s in signals])
more = "read_ms scale_ms short_ms sweep_ms lift_ms burst_delta prior r0 corrected patch_ms patch_delta".split()
thin = per.p0[::3].copy()
grid = per.p0[::2].copy()
C = np.array([429.5, 299.5])


def textured(gray):
    a = gray.copy()
    a[95:, 70:244] = 0
    a[95:, 610:790] = 0
    return cv.addWeighted(a, 2.5, cv.GaussianBlur(a, (0, 0), 4), -1.9, 64)


def vertical_flow(a, b):
    # Small displacements while the compass and XY stay fixed. Preserve all
    # temporal baselines and the spatial grid. Reduce pyramid work instead.
    opt = dict(winSize=(17, 17), maxLevel=2, criteria=(3, 12, 0.04), minEigThreshold=2.0e-6)
    p = per.p0
    q, s, e = cv.calcOpticalFlowPyrLK(a, b, p, None, **opt)
    mask = (s.ravel() > 0) & (e.ravel() < 24) & per.clear(q)
    p, q = p[mask], q[mask]
    if len(p) < 20:
        return np.empty((0, 2)), np.empty((0, 2))
    r, s, _ = cv.calcOpticalFlowPyrLK(b, a, q, None, **opt)
    good = (s.ravel() > 0) & (np.linalg.norm(r - p, axis=1) < 1.35)
    return p[good] - per.center, q[good] - per.center


class Camera:
    def __init__(self, library, flavor):
        self.lib = library
        self.ctx = library.openStream(1)
        if not self.ctx:
            raise RuntimeError("no native context")
        self.error = None
        self.cb = CALLBACK(self.bridge)
        self.pool = ThreadPoolExecutor(max_workers=3) if flavor == "parallel" else None
        self.flavor = "restore" if self.pool else flavor
        self.reset()
        self.turnlog = []
        self.driftlog = []

    def reset(self):
        self.track = deque(maxlen=120)
        self.images = {}
        self.panels = {}
        self.features = {}
        self.masked = {}
        self.short = {}
        self.wide = deque()
        self.inner = deque()
        self.yaw = 0.0
        self.last_h = -100
        self.position = None
        self.previous = 0.0
        self.precalc = {}

    def dispose(self):
        if self.pool:
            self.pool.shutdown()
        self.lib.closeStream(self.ctx)
        self.ctx = self.cb = None

    def step(self, t, sensors, frames, decode):
        now = perf_counter()
        if len(frames) == 1:
            self.reset()
        for tick, im in frames:
            gray = cv.cvtColor(im, cv.COLOR_BGR2GRAY)
            self.images[tick] = cv.resize(gray, (960, 540), interpolation=cv.INTER_AREA)
            self.panels[tick] = cv.resize(
                gray[120:888, 420:2200], (890, 384), interpolation=cv.INTER_AREA
            )
        for src in (self.images, self.features, self.masked, self.panels, self.short):
            for j in list(src):
                if t - j > (2 if src is self.panels or src is self.short else 6 if j % 2 else 48):
                    del src[j]
        self.stats = np.zeros(len(more))
        self.stats[:2] = decode, (perf_counter() - now) * 1000
        row = np.zeros(len(fields))
        s = np.require(sensors, dtype="d", requirements=["C", "A"])
        if self.lib.frame(
            self.ctx, t, s.ctypes.data, self.panels[t].ctypes.data, row.ctypes.data, self.cb
        ):
            if self.error:
                raise self.error
            raise RuntimeError(("native frame", t))
        if row[0] != t or not np.all(np.isfinite(row)):
            raise ValueError((t, row))
        return np.concatenate([row, self.stats])

    def bridge(self, ptr, marks, n):
        try:
            v = np.ctypeslib.as_array(ptr, shape=(22,))
            t = int(round(v[0]))
            v[0] = t
            if v[1] and v[4] <= 0.400001:
                mt = t / 60 - v[4]
                if self.position is not None:
                    then, pos = self.position
                    if mt - then > 1e-5 and np.linalg.norm(v[1:4] - pos) > 10 + 60 * (mt - then):
                        frame, panel = self.images[t], self.panels[t]
                        self.reset()
                        self.images[t], self.panels[t] = frame, panel
                self.position = mt, v[1:4].copy()
            self.track.append(v.copy())
            self.stats[6] = v[12]
            if v[5] >= 0:
                self.last_h = t
                self.yaw = 0.0
                self.features[t] = (
                    np.frombuffer(c.string_at(marks, 12 * n), dtype=mark)
                    if n
                    else np.empty(0, mark)
                )
            elif v[10] >= 12 and v[9] >= 260 and t - self.last_h <= 6:
                self.yaw += v[7]
                if abs(self.yaw) >= 0.36 and abs(self.yaw) <= 22 and t - self.last_h <= 4:
                    v[19] = self.yaw
            else:
                self.last_h = -100
                self.yaw = 0.0
            start = perf_counter()
            if (
                self.flavor != "plain"
                and v[11] <= 17
                and (v[14] <= 54 or abs(v[6]) > 0.65)
                and t - 2 in self.panels
            ):
                if self.flavor in ("restore", "lean", "balanced") and max(v[10], v[14]) <= (
                    42 if self.flavor != "lean" else 24
                ):
                    t1 = perf_counter()
                    shift = recover.locate(
                        patches.patches(self.panels[t - 2]), patches.patches(self.panels[t])
                    )
                    estimate = recover.recover(shift, self.previous, v)
                    self.stats[9:11] = 1000 * (perf_counter() - t1), estimate - v[6]
                    v[6] = estimate
                if self.flavor != "lean" or (
                    not self.stats[10] and (v[10] < 24 or (0.65 < abs(v[6]) < 1.6))
                ):
                    self.extra(t, v)
            self.previous = v[6]
            self.stats[2] = 1000 * (perf_counter() - start)
            if self.flavor == "lean" and v[11] < 16 and t - 2 in self.images:
                start = perf_counter()
                for j in list(self.precalc):
                    if t - j > 6:
                        del self.precalc[j]
                if abs(v[7]) >= 0.7 and (abs(v[12]) > 26 or abs(v[8]) > 26):
                    for j in [t - 1, t]:
                        self.precalc[j] = per.solve(
                            *per.matches(self.image(j - 1), self.image(j), thin)
                        )
                self.stats[3] += 1000 * (perf_counter() - start)
            if (
                self.flavor != "plain"
                and v[5] >= 0
                and v[11] < 16
                and len(self.track) >= 4
                and self.track[-4][5] >= 0
            ):
                delta = abs((v[5] - self.track[-4][5] + 180) % 360 - 180)
                if delta >= 3.5 and t - 6 in self.images:
                    start = perf_counter()
                    a = self.records()[-32:]
                    if len(per.needed(a[-4:])):
                        v[20] = self.turn(a, t)
                    self.stats[3] += 1000 * (perf_counter() - start)
            while self.wide and t - self.wide[0][0] > 210:
                self.wide.popleft()
            while self.inner and t - self.inner[0][0] > 210:
                self.inner.popleft()
            if self.flavor != "plain" and v[11] < 3 and v[1] and v[4] <= 0.200001 and v[20] == -999:
                start = perf_counter()
                changed = v[5] >= 0 and any(r[3] != v[3] for r in list(self.track)[-19:])
                if changed or self.wide or self.inner:
                    a = self.records()
                    if changed:
                        self.lift(a, t)
                    if self.wide or self.inner:
                        v[21] = rays.vertical(a, self.wide, self.inner, True)[-1]
                self.stats[4] = 1000 * (perf_counter() - start)
            return 0
        except BaseException as e:
            self.error = e
            return 1

    def records(self):
        return np.asarray(self.track).view(dtype).reshape(-1).view(np.recarray)

    def extra(self, t, v):
        for j in range(t - 2, t + 1):
            if j not in self.short:
                self.short[j] = textured(self.panels[j])
        a, b, c = [self.short[j] for j in range(t - 2, t + 1)]
        first = burst.fit(a, b)
        if first[4] < 16 or first[5] < 240:
            return
        second = burst.fit(b, c)
        scale = np.degrees(np.tan(np.radians(v[13] * 0.5)) / 640)
        if abs(first[0] + second[0]) * scale <= max(0.54, abs(v[6]) + 0.24):
            return
        bank = {t: [first, second, burst.fit(a, c)]}
        tmp = self.records()[-2:]
        val = belief.extra_motion(tmp, tmp, bank, 1, scale, "burst")
        if val != -999:
            self.stats[5] = val - v[6]
            v[6] = val

    def image(self, t):
        if t not in self.masked:
            self.masked[t] = contrast(self.images[t])
        return self.masked[t]

    def turn(self, a, t):
        def motion(j, stride):
            if self.flavor == "lean" and stride == 1:
                if j in self.precalc:
                    return self.precalc[j]
                return per.solve(*per.matches(self.image(j - 1), self.image(j), thin))
            return per.solve(
                *per.matches(
                    self.image(j - stride),
                    self.image(j),
                    grid if stride == 1 and self.flavor not in ("restore", "balanced") else per.p0,
                )
            )

        if self.pool:
            for j in range(t - 6, t + 1):
                self.image(j)
            z = np.array(list(self.pool.map(lambda j: motion(j, 1), range(t - 5, t + 1))))
        else:
            z = np.array([motion(j, 1) for j in range(t - 5, t + 1)])
        self.turnlog.append(np.column_stack((np.arange(t - 5, t + 1), z)))
        turn = rays.turns(
            a, {t: z}, "both", {"restore": 1, "balanced": 1, "lean": 3, "full": 2}[self.flavor]
        )
        self.stats[7] = turn[-1]
        if turn[-1] != -999 and abs(drift.speed(a, len(a) - 1)) >= 4:
            stored = {}
            for j in drift.history(a, len(a) - 1):
                b = int(a.t[j])
                if self.pool:
                    for k in range(b - 6, b + 1, 2):
                        self.image(k)
                    stored[b] = np.array(
                        list(self.pool.map(lambda k: motion(k, 2), range(b - 4, b + 1, 2)))
                    )
                else:
                    stored[b] = np.array([motion(k, 2) for k in range(b - 4, b + 1, 2)])
                self.driftlog.append(np.column_stack((np.arange(b - 4, b + 1, 2), stored[b])))
            turn = drift.correct(a, turn, {t: z}, stored, True)
            self.stats[8] = turn[-1] - self.stats[7]
        return turn[-1]

    def lift_pairs(self, a, t):
        return [(j, dz) for end, j, dz in elevation.pairs(a[-19:]) if end == t and t - j >= 12]

    def lift(self, a, t):
        pairs = self.lift_pairs(a, t)
        work = {}
        if self.pool:
            work = {
                j: self.pool.submit(per.matches, self.image(j), self.image(t)) for j, _ in pairs
            }
        for j, dz in pairs:
            m = self.features[t]
            z = self.features[j]
            _, u, v = np.intersect1d(z["id"], m["id"], assume_unique=True, return_indices=True)
            p = (z["uv"][u] - C) * 0.75
            q = (m["uv"][v] - C) * 0.75
            for inner in [True, False]:
                if not inner:
                    if self.flavor == "lean" and t - j != 24:
                        continue
                    if self.pool:
                        p, q = work[j].result()
                    elif self.flavor == "balanced":
                        p, q = vertical_flow(self.image(j), self.image(t))
                    else:
                        p, q = per.matches(
                            self.image(j), self.image(t), grid if self.flavor == "lean" else per.p0
                        )
                take = (abs(p[:, 0]) > (72 if inner else 85)) & (
                    np.linalg.norm(q - p, axis=1) > (1.7 if inner else 0.8)
                )
                if np.count_nonzero(take) < 20:
                    continue
                row = np.r_[t, j, dz, elevation.recover(p[take], q[take], dz)]
                if rays.usable_lift(row, inner):
                    (self.inner if inner else self.wide).append(row)


def load(name):
    with os.add_dll_directory(str(Path("x64/Release").resolve())):
        dll = c.CDLL(str((LIB / (name + ".dll")).resolve()))
    dll.openStream.argtypes = [c.c_int]
    dll.openStream.restype = c.c_void_p
    dll.frame.argtypes = [c.c_void_p, c.c_int, c.c_void_p, c.c_void_p, c.c_void_p, CALLBACK]
    dll.frame.restype = c.c_int
    dll.closeStream.argtypes = [c.c_void_p]
    dll.closeStream.restype = None
    return dll


def frames(k, sample):
    cap = per.source(k)
    if (
        not cap.isOpened()
        or abs(cap.get(5) - 60) > 0.04
        or cap.get(3) != 2560
        or cap.get(4) != 1440
    ):
        raise IOError(k)
    prev = -100
    try:
        for tick, s in sample:
            tick = int(tick)
            start = perf_counter()
            jump = tick - prev != 2
            if jump:
                if tick - prev <= 15:
                    raise IOError(("unexpected gap", prev, tick))
                cap.set(1, tick)
            batch = []
            for j in range(tick if jump else tick - 1, tick + 1):
                ok, im = cap.read()
                if not ok or int(cap.get(1)) != j + 1:
                    raise IOError((j, k))
                batch.append((j, im))
            prev = tick
            yield tick, s, batch, 1000 * (perf_counter() - start)
    finally:
        cap.release()


def run(k, args):
    cv.setNumThreads(1)
    sample = np.fromfile(OUT / (k + ".obs"), dtype=obs)
    if len(sample) != CLIPS[k] or np.any(np.diff(sample["t"]) <= 0):
        raise ValueError(k)
    if args.span:
        t = sample["t"] / 60
        sample = sample[(t >= args.span[0]) & (t <= args.span[1])]
    if not len(sample):
        raise ValueError("empty interval")
    cam = Camera(load(args.lib), args.mode)
    saved = []
    start = perf_counter()
    try:
        for packet in frames(k, sample):
            saved.append(cam.step(*packet))
            if len(saved) % 500 == 0:
                print(k, len(saved), round(perf_counter() - start, 1), flush=True)
    finally:
        cam.dispose()
    a = np.array(saved)
    path = OUT / f"live-{args.name}-{k}.csv"
    np.savetxt(
        path.with_suffix(".part"),
        a,
        delimiter=",",
        header=",".join(fields + more),
        comments="",
        fmt="%.10g",
    )
    for name, arr in [("sweep", cam.turnlog), ("shear", cam.driftlog)]:
        np.savetxt(path.with_suffix("." + name), np.array(arr).reshape(-1, 11), fmt="%.10g")
    path.with_suffix(".part").replace(path)
    print(
        k,
        len(a),
        round(perf_counter() - start, 2),
        np.round(np.percentile(a[:, 22], [50, 90, 99]), 2),
        flush=True,
    )


if __name__ == "__main__":
    import argparse, re

    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="NQCBMA")
    p.add_argument("--name", default="restore")
    p.add_argument("--lib", default="profile")
    p.add_argument(
        "--mode",
        choices=["plain", "full", "restore", "lean", "balanced", "parallel"],
        default="restore",
    )
    p.add_argument("--span", type=float, nargs=2)
    args = p.parse_args()
    if not set(args.keys) <= set(CLIPS) or not all(
        re.fullmatch("[a-zA-Z0-9_-]+", s) for s in (args.name, args.lib)
    ):
        p.error("invalid arguments")
    for k in args.keys:
        run(k, args)
