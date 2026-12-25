"""Score finished replays. Labels and old UI readings are available only here."""

import json
from camera import np, OUT, LIB, CLIPS, belief
from measure import read, evaluate
from audit import stats
from rays_audit import residuals, extra
from angles import SCENES
from continuous import position
from measure import references
from pathlib import Path

NEW = "live-restore"
BASE = "ray-shear"
FIRST = "live-first"
LABELS = {
    FIRST: "单遍初版",
    NEW: "单遍补偿版",
    BASE: "上轮两遍",
    "geometry-depth": "两遍 · 中央景深",
    "geometry-edge": "两遍 · 边缘景深",
    "geometry-arm": "两遍 · 跟随距离",
    "geometry-joint": "两遍 · 中央景深和距离",
    "geometry-paired": "两遍 · 边缘景深和距离",
}
PHASES = ["check", "adjacent", "grass"]


def clock(rows):
    v = {
        c: np.concatenate([r[c] for r in rows])
        for c in rows[0].dtype.names
        if c.endswith("_ms") or c == "cost"
    }
    total = v["cost"] - v["profile_ms"]
    v["without_profile"] = total
    out = {}
    for name, x in v.items():
        q = x[x > 0.5]
        out[name] = [
            int(len(x)),
            round(float(x.mean()), 3),
            *np.percentile(x, [50, 90, 95, 99, 100]).round(3).tolist(),
            len(q),
            round(float(np.median(q)), 2) if len(q) else None,
        ]
    out["over33"] = int(sum(total > 1000 / 30))
    return out


def accuracy(tag, short=False):
    result = {}
    by = {}
    all_values = []
    for phase in PHASES:
        rows = residuals(tag, phase)
        values = [r[2] for r in rows]
        for t, g, v in rows:
            by.setdefault(g, []).append(v)
        result[phase] = stats(values)
        all_values.extend(values)
    result["extra"] = stats(all_values)
    for g, v in by.items():
        result["scene_" + g] = stats(v)
    if short:
        return result
    full = evaluate(tag, "QCBNM")
    result["all"] = stats([z[-1] for z in full])
    result["flight"] = stats([z[-1] for z in full if z[2] == "flight"])
    result["reserve"] = stats([z[-1] for z in evaluate(tag, "A")])
    for k in "QCBNM":
        result[k] = stats([z[-1] for z in full if z[1] == k])
    return result


def diff():
    a = evaluate(BASE, "QCBNMA")
    b = evaluate(NEW, "QCBNMA")
    changed = []
    for r, s in zip(a, b, strict=True):
        if r[1:6] != s[1:6]:
            raise ValueError("different labels")
        x, y = r[-1], s[-1]
        if np.isnan(x) and np.isnan(y) or abs(y - x) < 0.1:
            continue
        changed.append(
            [r[1], r[3] / 60, *[float(round(z, 2)) if np.isfinite(z) else None for z in [x, y]]]
        )
    return changed


def report():
    results = {tag: accuracy(tag) for tag in LABELS}
    cases = {}
    for m in ["lean", "balanced", "restore", "parallel", "occluded", "arcs"]:
        tag = "spot-" + m
        cases[m] = accuracy(tag, True)
        cases[m]["timing"] = clock([read(tag, k) for k in "NM"])
    clips = [read(NEW, k) for k in CLIPS]
    x = np.concatenate(clips).view(np.recarray)
    sample = x.arm[x.observability >= 2]
    geom = np.vstack(
        [
            np.loadtxt(LIB / f"geometry-{k}.csv", delimiter=",", skiprows=1, ndmin=2)
            for k in CLIPS
            if (LIB / f"geometry-{k}.csv").read_text().count("\n") > 1
        ]
    )
    geometry = dict(
        n=len(geom),
        arms=int(sum(geom[:, 2] != 6.3)),
        depths=int(sum(geom[:, 1] != 100)),
        edges=int(sum(geom[:, 6] != 100)),
        probes=int(sum(x.profile_ms > 0)),
        supported=len(sample),
        arm_quantiles=np.round(np.percentile(sample, [10, 25, 50, 75, 90]), 2).tolist(),
        depth=int(sum(x.samples >= 8)),
        patches=int(sum(x.patch_ms > 0)),
        applied=int(sum(abs(x.patch_delta) > 0.1)),
    )
    paired = {}
    timing = np.concatenate([belief.table(LIB / f"paired-{k}.csv") for k in "NM"]).view(np.recarray)
    for name in ("serial", "parallel"):
        sel = timing[name + "_cost"] - timing[name + "_profile_ms"]
        paired[name] = [
            len(sel),
            float(np.mean(sel)),
            *np.percentile(sel, [50, 90, 95, 99, 100]).round(3).tolist(),
            int(sum(sel > 1000 / 30)),
        ]
    out = dict(
        results=results,
        cold=cases,
        timing=clock(clips),
        geometry=geometry,
        changed=diff(),
        paired=paired,
    )
    (OUT / "online-results.json").write_text(
        json.dumps(out, indent=2, ensure_ascii=False, allow_nan=False), encoding="utf8"
    )
    return out


def page(results):
    notes = [
        "转镜中比较两种单遍估计。白色虚线圈是人工标注，录像原有的橙色提示没有参与姿态估计。",
        "先停在下压结束处。初版连续几帧没有跟到地物，补偿版从相邻影像找回了这段运动。",
        "下降需要同一地物在多张图像里留下轨迹。标记消失时，当前估计没有通过显示条件。",
        "上升时比较近景和远景。两个单遍版本有时重合。仪表仍在原始录像中，估计器没有提取读数。",
        "10:29 录像的横移草坡。可以切换带“两遍”字样的四组几何对照，查看相机距离和地物深度对同一次转镜的影响。",
        "角色停下后仍有偏差。此时缺少转向或升降，补回快速转动的办法无法纠正旧误差。",
    ]
    data = []
    for j in [1, 0, 2, 3, 4, 5]:
        k, lo, hi, title, focus, _ = SCENES[j]
        group = "field" if k == "N" else "slope"
        marks = {i: pt.tolist() for g, i, pt in references(k) if g == group}
        for phase in PHASES[:2] if k == "N" else ["grass"]:
            for i, _, xy in extra(phase):
                marks[i] = xy.tolist()
        rows = []
        for t in range(round(lo * 60), round(hi * 60), 2):
            if not (OUT / "sequences" / f"{k}{t}.jpg").is_file():
                raise FileNotFoundError(t)
            rows.append(
                dict(
                    t=t,
                    ref=marks.get(t),
                    values={tag: position(tag, k, t, group) for tag in LABELS},
                )
            )
        start = round((focus - lo) * 30)
        if not rows[start]["ref"]:
            raise ValueError(title)
        data.append(
            dict(
                k=k,
                frame=start,
                title=title,
                rows=rows,
                old=BASE if j in (2, 3, 4, 5) else FIRST,
                candidate="geometry-arm" if j == 4 else NEW,
                note=notes[j],
            )
        )
    template = (Path(__file__).resolve().parents[1] / "general/continuous.html").read_text(
        encoding="utf8"
    )
    template = template.replace("空间锚点 · 连续回放", "空间锚点 · 单遍估计")
    for token, new in [
        ('href="index.html">上轮逐帧对照', 'href="angles.html">上轮两遍回放'),
        ("位置与跟随表现", "位置与可见性"),
        ("移动 P50 / P90", "追加标注命中"),
        (
            "let info=stats.development[key].all,m=stats.badge[key]?.move",
            "let info=stats[key].all,m=stats[key].extra[4]",
        ),
        ("(m?m[2].toFixed(1)+' / '+m[3].toFixed(1):'—')", "(m+' / 80')"),
        ("+'　视场 '+f.toFixed(1)+'°'", "+(p===null?'':'　俯仰 '+p.toFixed(1)+'°')"),
    ]:
        if template.count(token) != 1:
            raise ValueError(token)
        template = template.replace(token, new)
    template = (
        template[: template.index("<p>位置取五段")]
        + """<p>前 3 列为五段录像的 249 个标注。误差取 2560 × 1440 像素画面的二维距离。缺失投影计入总数，分位数只统计可见点。末列的 80 个相邻帧另计。</p>
    <p>单遍方案按时间输入原始画面、已采样坐标和朝向。几何对照在上轮两遍流程中单独改变指定量。页面播放使用离线计算的结果，无法代表实时延迟。</p>"""
        + template[template.index("</main>") :]
    )
    payload = json.dumps([LABELS, data, results], ensure_ascii=False, allow_nan=False)
    (OUT / "online.html").write_text(template.replace("__JSON__", payload), encoding="utf8")
    print(len(data), sum(len(s["rows"]) for s in data), "frames", data[0]["frame"])


if __name__ == "__main__":
    out = report()
    for tag, v in out["results"].items():
        print(tag, v["all"], v["flight"], v["reserve"], v["extra"])
    print(out["geometry"])
    page(out["results"])
