"""Score only after camera estimation. Additional frames are temporally correlated."""

import json
from audit import stats
from settle import SOURCE
from measure import GOALS, read, references, pixel, evaluate, OUT
import csv
import numpy as np
from pathlib import Path


def extra(phase):
    with (Path(__file__).resolve().parent / f"angles-{phase}.csv").open() as fp:
        return [
            (int(r["frame"]), r["segment"], np.array([int(r["x"]), int(r["y"])]))
            for r in csv.DictReader(fp)
        ]


def residuals(tag, phase):
    x = read(tag, "M" if phase == "grass" else "N")
    compass = np.maximum.accumulate(np.where(x.h >= 0, np.arange(len(x)), 0))
    rows = []
    for tick, g, xy in extra(phase):
        i = np.searchsorted(x.t, tick)
        assert x.t[i] == tick
        j = compass[i]
        pt = (
            pixel(x[i], GOALS["slope" if phase == "grass" else "field"], x.h[j])
            if x.t[i] - x.t[j] <= 6
            else None
        )
        err = float(np.linalg.norm(pt - xy)) if pt is not None else np.nan
        rows.append((tick, g, err))
    return rows


NEW = "ray-shear"
TAGS = [
    "hud",
    SOURCE,
    "ray-both",
    "ray-consensus",
    "ray-chain",
    "ray-parallax",
    NEW,
    "ray-all",
    "mask-" + SOURCE,
    "mask-" + NEW,
]


def gauges(tag):
    base = read(SOURCE, "N")
    hud = read("hud", "N")
    r = read(tag, "N")
    m = (hud.steep < 0) & (r.follow != -999) & (base.follow != -999)
    diff = abs(r.follow[m] - hud.steep[m])
    return [len(diff), *np.percentile(diff, [50, 90, 99]).round(3).tolist(), int(sum(diff > 10))]


def report(tag):
    full = evaluate(tag, "QCBNM")
    result = {
        "all": stats([z[-1] for z in full]),
        "flight": stats([z[-1] for z in full if z[2] == "flight"]),
        "reserve": stats([z[-1] for z in evaluate(tag, "A")]),
        "gauge_proxy": gauges(tag),
    }
    for phase in ["check", "adjacent", "grass"]:
        rows = residuals(tag, phase)
        result[phase] = stats([z[-1] for z in rows])
        for g in set(r[1] for r in rows):
            result[phase + "_" + g] = stats([z[-1] for z in rows if z[1] == g])
    return result


def paired():
    base = evaluate(SOURCE, "QCBNM")
    new = evaluate(NEW, "QCBNM")
    a = np.asarray([r[-1] for r in base])
    b = np.asarray([r[-1] for r in new])
    ok = np.isfinite(a) & np.isfinite(b)
    detail = []
    for old, cur in zip(base, new):
        assert old[1:6] == cur[1:6]
        if not np.isfinite(cur[-1]) and not np.isfinite(old[-1]):
            continue
        if abs(old[-1] - cur[-1]) <= 0.1:
            continue
        detail.append(
            [
                old[1],
                old[3] / 60,
                *[round(float(x), 2) if np.isfinite(x) else None for x in [old[-1], cur[-1]]],
            ]
        )
    print("changed", detail)
    return dict(
        shared=stats(a[ok]),
        candidate=stats(b[ok]),
        gained=int(sum(np.isfinite(b) & ~ok)),
        lost=int(sum(np.isfinite(a) & ~ok)),
        closer=int(sum(a - b > 0.1)),
        farther=int(sum(b - a > 0.1)),
        events=detail,
    )


def audit():
    regular = [t for g, t, pt in references("N")]
    checked = [t for t, g, pt in extra("check")]
    adjacent = [t for t, g, pt in extra("adjacent")]
    assert len(checked) == 30 and len(adjacent) == 36
    grass = [t for t, g, pt in extra("grass")]
    assert len(set(grass)) == 14 and not set(grass).intersection(t for g, t, pt in references("M"))
    assert len(set(regular + checked + adjacent)) == len(regular) + 66
    data = {}
    for tag in TAGS:
        r = report(tag)
        print(
            tag,
            r["all"],
            r["flight"],
            r["reserve"],
            r["check"],
            r["adjacent"],
            r["gauge_proxy"],
            flush=True,
        )
        data[tag] = r
    for tag in ["ray-center", "ray-turn", "ray-lift"]:
        print("N", tag, stats([z[-1] for z in evaluate(tag, "N")]), gauges(tag))
    m = paired()
    (OUT / "rays-audit.json").write_text(
        json.dumps({"results": data, "paired": m}, allow_nan=False, indent=2)
    )


if __name__ == "__main__":
    audit()
