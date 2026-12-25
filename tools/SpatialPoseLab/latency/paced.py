"""Wall-clock playback. Compare actual completion time to each display deadline.
Predecode one segment for pacing. The filter gets only the current packet.
"""

from engine import *
from raw import Raw
from concurrent.futures import ThreadPoolExecutor
import time


class Lane(Raw):
    # Worker owns its history and sees immutable images plus copied measurements.
    def __init__(self, extra, urgent):
        self.urgent = urgent
        self.pool = ThreadPoolExecutor(max_workers=3) if extra else None
        self.flavor = "restore"
        self.turnlog = []
        self.driftlog = []
        self.reset()

    def lift_pairs(self, a, t):
        pairs = super().lift_pairs(a, t)
        if self.urgent:
            if not any(abs(dz) >= 2 for _, dz in pairs):
                return []
            # Three concurrent matches when a preceding job is still occupying
            # the outer lane. Keep the full spatial grid and several baselines.
            if self.backlog > 0.035 and len(pairs) > 3:
                return [pairs[0], pairs[len(pairs) // 2], pairs[-1]]
        return pairs

    def compute(self, packet):
        tick, started, screen, centre, history, marks = packet
        now = perf_counter()
        self.backlog = now - started
        if now - started > 0.22:
            return tick, None, 0.0
        self.features = marks
        self.images = screen
        self.panels = centre
        self.track = history
        self.stats = np.zeros(len(more))
        self.proof = (0, 0, 0, 0, 0)
        self.short = {j: v for j, v in self.short.items() if j >= tick - 2}
        self.masked = {j: v for j, v in self.masked.items() if j >= tick - 48}
        v = history[-1].copy()
        if not self.pool:
            if v[11] <= 17 and (v[14] <= 54 or abs(v[6]) > 0.65) and tick - 2 in centre:
                if max(v[10], v[14]) <= 42 and (not self.urgent or v[10] <= 24):
                    delta = front.recover.locate(
                        front.patches.patches(centre[tick - 2]), front.patches.patches(centre[tick])
                    )
                    v[6] = front.recover.recover(delta, self.previous, v)
                if not self.urgent:
                    self.extra(tick, v)
            self.previous = v[6]
        else:
            a = self.records()
            if v[11] < 16 and tick - 6 in screen and len(a) >= 4 and len(per.needed(a[-4:])):
                v[20] = self.turn(a[-32:], tick)
            for q in (self.wide, self.inner):
                while q and tick - q[0][0] > 210:
                    q.popleft()
            if v[11] < 3 and v[1] and v[4] <= 0.200001 and v[20] == -999:
                if any(r[3] != v[3] for r in history[-19:]):
                    self.lift(a, tick)
                if self.wide or self.inner:
                    v[21] = rays.vertical(a, self.wide, self.inner, True)[-1]
        value = np.array([v[6], v[20], v[21], *self.proof[:2]], dtype="d")
        return tick, value, 1000 * (perf_counter() - now)


class Player(front.Camera):
    def __init__(self, api, urgent):
        super().__init__(api, "plain")
        self.filters = [api.createFilter(m) for m in (0, 5, 6)]
        if not all(self.filters):
            raise RuntimeError("createFilter")
        self.lanes = [Lane(False, urgent), Lane(True, urgent)]
        self.queues = [ThreadPoolExecutor(max_workers=1) for _ in self.lanes]
        self.pending = [deque() for _ in self.lanes]
        self.jobs = []
        self.generation = 0

    def drain(self, t, end=False):
        for j, q in enumerate(self.pending):
            while q and (end or q[0][0].done()):
                task, gen = q.popleft()
                origin, value, work = task.result()
                accepted = 0
                if not end and value is not None and gen == self.generation:
                    for f in self.filters:
                        accepted = self.lib.deliver(f, origin, j, value.ctypes.data)
                        if accepted < 0:
                            raise RuntimeError("packet range")
                self.jobs.append(
                    [
                        origin,
                        j,
                        t if not end else -1,
                        work,
                        accepted,
                        -999 if value is None else value[1],
                        -999 if value is None else value[2],
                    ]
                )

    def finish(self):
        try:
            self.drain(-1, True)
        finally:
            for q in self.queues:
                q.shutdown()
            self.lanes[1].pool.shutdown()
            for f in self.filters:
                self.lib.freeFilter(f)
            super().dispose()

    def push(self, t, s, images, start):
        self.lib.prepare(0, None, 0)
        for k, wide, panel in images:
            self.images[k], self.panels[k] = wide, panel
        for src, age in ((self.images, 48), (self.panels, 2), (self.features, 48)):
            for i in list(src):
                if t - i > (6 if i % 2 and age > 6 else age):
                    del src[i]
        self.stats = np.zeros(len(more))
        row = np.zeros(len(fields))
        if self.lib.frame(
            self.ctx, t, s.ctypes.data, self.panels[t].ctypes.data, row.ctypes.data, self.cb
        ):
            if self.error:
                raise self.error
            raise RuntimeError(t)
        if len(self.track) == 1:
            self.generation += 1
            # A packet touching an earlier generation is never submitted.
            if self.generation > 1:
                for lane, q in zip(self.lanes, self.queues):
                    q.submit(lane.reset)
        self.drain(t)
        out = []
        for f in self.filters:
            params = np.array([-1.0, -1.0, -1.0, 0.0, 0.0])
            z = np.empty(len(tags))
            if self.lib.consume(f, params.ctypes.data, z.ctypes.data):
                raise RuntimeError("consume")
            out.append(z)
        packet = (
            t,
            start,
            self.images.copy(),
            self.panels.copy(),
            tuple(self.track),
            self.features.copy(),
        )
        for j, lane in enumerate(self.lanes):
            if j == 1 and row[5] < 0:
                continue
            if len(self.pending[j]) >= 8:
                self.jobs.append([t, j, -2, 0.0, 0, -999, -999])
                continue
            self.pending[j].append((self.queues[j].submit(lane.compute, packet), self.generation))
        return row, out


def decode(k, lo, hi, mask):
    sample = np.fromfile(OUT / f"{k}.obs", dtype=obs)
    t = sample["t"] / 60
    for tick, s, frames, _ in front.frames(k, sample[(t >= lo) & (t <= hi)]):
        pack = []
        for j, im in frames:
            if mask:
                im[310:888, 560:908] = 0
                im[310:888, 1640:2000] = 0
            gray = cv.cvtColor(im, cv.COLOR_BGR2GRAY)
            pack.append(
                (
                    j,
                    cv.resize(gray, (960, 540), interpolation=cv.INTER_AREA),
                    cv.resize(gray[120:888, 420:2200], (890, 384), interpolation=cv.INTER_AREA),
                )
            )
        yield tick, np.require(s, dtype="d", requirements=["C", "A"]), pack


def run(k, mask, name, urgent):
    api = bind()
    output = [[], [], []]
    jobs = []
    times = []
    for lo, hi in RANGES[k]:
        data = list(decode(k, lo, hi, mask))
        player = Player(api, urgent)
        latest = -1
        try:
            origin = perf_counter()
            for i, (t, s, frames) in enumerate(data):
                due = origin + (t - data[0][0]) / 60
                while (pause := due - perf_counter()) > 0.0005:
                    time.sleep(pause - 0.00045)
                while perf_counter() < due:
                    pass
                start = perf_counter()
                row, z = player.push(t, s, frames, due)
                finish = perf_counter()
                times.append(
                    (
                        t,
                        (start - due) * 1000,
                        (finish - start) * 1000,
                        (finish - due) * 1000,
                        row[39],
                        row[40],
                        row[41],
                        row[51],
                    )
                )
                for d, r in zip(output, z):
                    saved = np.r_[row, player.stats, r, np.zeros(len(details))]
                    saved[fields.index("follow")] = r[0]
                    saved[fields.index("eligible")] = r[1]
                    d.append(saved)
        finally:
            player.finish()
        jobs.extend(player.jobs)
        print(
            name, k, lo, "ready", int(sum(x[3] < 1000 / 30 for x in times)), len(times), flush=True
        )
        del player, data
    for mode, x in zip(["base", "wait", "hold"], output):
        np.save(LAB / f"{name}-{mode}-{k}.npy", x)
    np.save(LAB / f"{name}-jobs-{k}.npy", jobs)
    np.save(LAB / f"{name}-wall-{k}.npy", times)


if __name__ == "__main__":
    cv.setNumThreads(1)
    p = argparse.ArgumentParser()
    p.add_argument("--keys", default="MN")
    p.add_argument("--mask", action="store_true")
    p.add_argument("--urgent", action="store_true")
    p.add_argument("--name", default="real")
    args = p.parse_args()
    if not set(args.keys) <= set(RANGES) or not args.name.isalpha():
        p.error("bad argument")
    for k in args.keys:
        run(k, args.mask, args.name, args.urgent)
