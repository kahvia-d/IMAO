"""Read independent pitch constraints, re-register against trusted past frames.
Only directly solved (not propagated) keyframes can become new references.
"""

from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
import csv
import sys
from lab import OUT, rows, np, cv
from panels import inside, WINDOWS
from rotation import consensus, subset, wrap, basis, match


def transfer(req):
    f, j, h, H, p, key = req
    a, A = subset(key, j)
    b, B = subset(key, f)
    r, s = match(A, B, 0.80).T
    result = consensus(a[r], b[s], wrap(h - H), relative=True)
    if result is None:
        return
    R, I, e = result
    spread = np.ptp(b[s[I], 0])
    if I.sum() < 13 or spread < 155 or e > 1:
        return
    axes = R @ basis(H, p)
    yaw = np.degrees(np.arctan2(axes[2, 0], -axes[2, 1]))
    pitch = np.degrees(np.arcsin(axes[2, 2]))
    if abs(wrap(yaw - h)) > 2.2 or abs(axes[0, 2]) > 0.02 or abs(pitch) > 48:
        return
    return pitch


def gather(pools):
    groups = defaultdict(list)
    for pool in pools:
        with (OUT / f"pairs-{pool}.csv").open() as file:
            for r in csv.DictReader(file):
                v = {k: float(x) for k, x in r.items() if k != "key"}
                if not np.isfinite(v["p1"]):
                    continue
                if v["span"] < 150 or v["n"] < 10 or v["err"] > 1 or abs(v["turn"] - v["dh"]) > 2:
                    continue
                groups[int(v["frame"])].append(v["p1"])
    return groups


def robust(votes):
    if len(votes) < 2:
        return np.nan
    votes = np.array(votes)
    good = abs(votes - np.median(votes)) < 1.25
    if good.sum() < 2 or good.sum() <= len(votes) / 2:
        return np.nan
    return np.median(votes[good])


def run(pools, query="Q"):
    cv.setNumThreads(1)
    direct = gather(pools)
    queries = [
        (int(f), np.array([x, y, z]), h, sc)
        for f, x, y, z, sc, h in rows(query)
        if f % 12 == 0 and inside(f, WINDOWS[query])
    ]
    results = {}
    todo = []
    refs = []
    for f, pos, h, sc in queries:
        if sc < 0.8 or h < 0 or not 330 <= pos[2] <= 367:
            continue
        p = robust(direct[f])
        if np.isfinite(p):
            refs.append((f, pos, h, p))
            results[f] = [p, p, len(direct[f]), 0]
            continue
        candidates = []
        for j, xyz, H, P in refs[-75:]:
            dist = np.linalg.norm(xyz - pos)
            if 0 < f - j <= 600 and dist <= 10 and abs(wrap(h - H)) < 24:
                candidates.append((dist + 0.2 * abs(wrap(h - H)) + 0.004 * (f - j), j, H, P))
        for _, j, H, P in sorted(candidates)[:5]:
            todo.append((f, j, h, H, P, query))
    transfers = defaultdict(list)
    with ThreadPoolExecutor(4) as ex:
        for q, p in zip(todo, ex.map(transfer, todo)):
            if p is not None:
                transfers[q[0]].append(p)
    for f, _, _, _ in queries:
        if f in results:
            continue
        tp = transfers[f]
        p = robust(tp + direct[f])
        results[f] = [np.nan, p if tp else np.nan, len(direct[f]), len(tp)]
    output = np.array([[f, *results[f]] for f, _, _, _ in queries])
    np.savetxt(
        OUT / f'recover-{"-".join(pools)}.csv',
        output,
        delimiter=",",
        comments="",
        header="frame,direct,final,n_direct,n_registered",
        fmt=["%d", "%.6f", "%.6f", "%d", "%d"],
    )
    for a, b in (
        [(73, 111)]
        if query == "C"
        else [(81, 109), (109, 134), (134, 161), (251, 265), (265, 281), (281, 292), (299, 309)]
    ):
        sel = output[(output[:, 0] >= a * 60) & (output[:, 0] < b * 60)]
        print(a, b, len(sel), np.isfinite(sel[:, 1:3]).sum(0))


if __name__ == "__main__":
    run(sys.argv[1:] or ["Q"])
