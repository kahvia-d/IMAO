"""Scoring and validation only. Input modules never import this file."""

from engine import *
from measure import GOALS, read, references, pixel, evaluate
from rays_audit import extra
from audit import stats
import json


def target(a, t, g):
    i = np.searchsorted(a.t, t, side="right") - 1
    if i < 0 or t - a.t[i] > 2:
        return
    h = i
    while h >= 0 and a.t[h] >= t - 6:
        if a.h[h] >= 0:
            return pixel(a[i], GOALS[g], a.h[h])
        h -= 1


def errors(label, mode, subset):
    out = []
    for k in "NM" if subset == "extra" else subset:
        a = readout(label, mode, k)
        if subset == "extra":
            groups = [
                ("field" if k == "N" else "slope", t, xy, kind)
                for phase in (["grass"] if k == "M" else ["check", "adjacent"])
                for t, kind, xy in extra(phase)
            ]
        else:
            groups = [(g, t, xy, g) for g, t, xy in references(k)]
        for g, t, xy, kind in groups:
            pt = target(a, t, g)
            err = np.nan if pt is None else float(np.linalg.norm(pt - xy))
            out.append((k, kind, t, err))
    return out


def evaluate_case(label, mode):
    r = {}
    if label in ["primary", "matched"]:
        full = errors(label, mode, "QCBNM")
        r["all"] = stats([z[-1] for z in full])
        r["flight"] = stats([z[-1] for z in full if z[1] == "flight"])
        r["reserve"] = stats([z[-1] for z in errors(label, mode, "A")])
    extra_rows = errors(label, mode, "extra")
    r["extra"] = stats([z[-1] for z in extra_rows])
    for segment in ["grass", "dive", "turn", "rise", "descend"]:
        r[segment] = stats([z[-1] for z in extra_rows if z[1] == segment])
    return r


def show(label, modes):
    for m in modes:
        x = evaluate_case(label, m)
        print(
            label,
            m,
            x.get("all", ""),
            x["extra"],
            [x[k][-1] for k in ["grass", "dive", "turn", "rise", "descend"]],
        )
