"""Compute independent upright rotation constraints. This stage never reads labels."""

from lab import rows, np, cv, OUT
from rotation import edge, wrap
import sys
from concurrent.futures import ThreadPoolExecutor
import time
import csv


def inside(f, intervals):
    return any(a * 60 <= f < b * 60 for a, b in intervals)


WINDOWS = dict(
    A=[(0, 32), (53, 88), (101, 111), (136, 153)],
    B=[(4, 27), (44, 56), (77, 97)],
    C=[(73, 111)],
    Q=[(81, 161), (251, 292), (299, 309)],
)


def gallery(keys):
    return [
        (k, int(f), x, y, z, h)
        for k in keys
        for f, x, y, z, c, h in rows(k)
        if f % 24 == 0
        and inside(f, WINDOWS[k])
        and c >= 0.8
        and h >= 0
        and 330 <= z <= 367
        and (OUT / k / f"{int(f)}.png").exists()
    ]


def requests(pool, query="Q"):
    old = gallery(pool)
    q = rows(query)
    for f, x, y, z, c, h in q:
        f = int(f)
        if not inside(f, WINDOWS[query]) or f % 12:
            continue
        if c < 0.8 or h < 0 or not 330 <= z <= 367:
            continue
        options = []
        for k, j, X, Y, Z, H in old:
            if k == query and not 12 <= f - j <= 60 * 14:
                continue
            dh = wrap(h - H)
            d = np.linalg.norm([x - X, y - Y, z - Z])
            if d > 24 or not 5 <= abs(dh) <= 36:
                continue
            options.append((d + 0.40 * abs(abs(dh) - 14), k, j, H, dh, d))
        chosen = []
        for _, k, j, H, dh, d in sorted(options):
            if any(k == l and abs(H - H2) < 2 and abs(j - r) < 132 for l, r, H2 in chosen):
                continue
            chosen.append((k, j, H))
            yield (f, k, j, dh, d)
            if len(chosen) >= 10:
                break


def solve(req, query="Q"):
    f, k, j, dh, d = req
    z = edge((k, j), (query, f), dh)
    return [f, k, j, dh, d, *([np.nan] * 6 if z is None else z)]


if __name__ == "__main__":
    cv.setNumThreads(1)
    for pool in sys.argv[1:] or ["Q", "ABC"]:
        req = list(requests(pool))
        print(pool, len(req), flush=True)
        start = time.perf_counter()
        with (OUT / f"pairs-{pool}.csv").open("w", newline="") as w, ThreadPoolExecutor(4) as ex:
            writer = csv.writer(w)
            writer.writerow("frame,key,ref,dh,d,p0,p1,turn,n,span,err".split(","))
            for i, row in enumerate(ex.map(solve, req)):
                writer.writerow(row)
                if i % 500 == 0:
                    print(i, "%.1fs" % (time.perf_counter() - start), flush=True)
                    w.flush()
