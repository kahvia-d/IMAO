"""Generate a local-only viewer and quantitative report, after all tracking."""

from grade import *
from functools import lru_cache
from angles import SCENES

LIVE = ["real", "repeat", "black", "fast", "again", "shade", "after"]
METHODS = {
    "wide/base": "宽遮挡 · 原确认条件",
    "wide/wait": "宽遮挡 · 延后确认",
    "black/hold": "宽遮挡 · 后台实测",
    "shade/hold": "宽遮挡 · 精简补偿",
    "clear/base": "原片 · 同步参照",
    "real/hold": "原片 · 后台实测",
    "repeat/hold": "原片 · 后台复测",
    "fast/hold": "原片 · 精简补偿",
    "again/hold": "原片 · 精简补偿复测",
    "after/hold": "原片 · 恢复完整计算",
    "clear/four": "延迟 4 帧 · 原升降条件",
    "clear/hold4": "延迟 4 帧 · 连续验证",
    "skip/wait": "丢 1/5 · 等间隔配对",
    "adapt/wait": "丢 1/5 · 实际间隔配对",
    "gap/wait": "连丢 3 帧 · 等间隔配对",
    "holes/wait": "连丢 3 帧 · 实际间隔配对",
    "arcs/wait": "只遮仪表弧线附近",
}


@lru_cache(None)
def media(label, mode, k):
    x = readout(label, mode, k)
    # When a worker misses a frame, only a result that had actually arrived
    # by the end of that display period is available. Never use a later frame.
    ready = x.t.astype("d").copy()
    if label in LIVE:
        w = np.load(LAB / f"{label}-wall-{k}.npy")
        ready += w[:, 3] * 0.06
    return x, ready


def value(key, k, t):
    label, mode = key.split("/")
    a, ready = media(label, mode, k)
    i = int(np.searchsorted(a.t, t, side="right") - 1)
    while i >= 0 and ready[i] > t + 2:
        i -= 1
    if i < 0 or t - a.t[i] > 2 or a.age[i] + (t - a.t[i]) / 60 > 0.200001:
        return [None, None, None, -1]
    r = a[i]
    j = i
    while j >= 0 and t - a.t[j] <= 6 and a.h[j] < 0:
        j -= 1
    pt = (
        pixel(r, GOALS["slope" if k == "M" else "field"], a.h[j])
        if j >= 0 and t - a.t[j] <= 6
        else None
    )
    return [
        *([None, None] if pt is None else np.round(pt, 2).tolist()),
        None if r.follow == -999 else round(float(r.follow), 2),
        round((t - a.t[i]) / 2),
    ]


def presented(key):
    values = []
    for phase in ["check", "adjacent", "grass"]:
        k = "M" if phase == "grass" else "N"
        for tick, segment, target_xy in extra(phase):
            u, v, _, _ = value(key, k, tick)
            err = float(np.linalg.norm([u, v] - target_xy)) if u is not None else np.nan
            values.append((segment, err))
    return {
        name: stats([x for part, x in values if name == "extra" or name == part])
        for name in ["extra", "grass", "rise", "descend", "turn", "dive"]
    }


def wall(label):
    t, jobs = [
        np.vstack([np.load(LAB / f"{label}-{kind}-{k}.npy") for k in "NM"])
        for kind in ("wall", "jobs")
    ]

    def summary(x):
        return np.percentile(x, [50, 90, 95, 99, 100]).round(3).tolist() if len(x) else []

    result = {
        "n": len(t),
        "core_ms": summary(t[:, 2]),
        "ready_ms": summary(t[:, 3]),
        "over33": int(sum(t[:, 3] > 1000 / 30)),
    }
    for lane, name in enumerate(["short", "outer"]):
        pack = jobs[jobs[:, 1] == lane]
        delivered = pack[pack[:, 4] == 1]
        active = delivered[(delivered[:, 5] != -999) | (delivered[:, 6] != -999)]
        result[name] = dict(
            count=len(pack),
            accepted=len(delivered),
            expired=int(sum((pack[:, 4] == 0) & (pack[:, 2] > 0))),
            overflow=int(sum(pack[:, 2] == -2)),
            remaining=int(sum(pack[:, 2] == -1)),
            cost_ms=summary(pack[:, 3]),
            frames=summary((delivered[:, 2] - delivered[:, 0]) * 0.5),
            active=len(active),
            active_lag=summary((active[:, 2] - active[:, 0]) * 0.5),
        )
    return result


def diagnostic(key, k, t):
    label, mode = key.split("/")
    a, ready = media(label, mode, k)
    i = np.searchsorted(a.t, t)
    if i == len(a) or a.t[i] != t:
        return dict(cost=None, note="原始输入缺帧")
    r = a[i]
    cost = float((ready[i] - t) * 1000 / 60) if label in LIVE else None
    note = {
        1: "位置过期",
        2: "跟踪过期",
        3: "朝向过期",
        4: "条件不满足",
        5: "尚未确认",
        6: "旧姿态过期",
        7: "角度冲突",
        8: "等待再次确认",
        10: "转镜校正",
        11: "重复转镜确认",
        12: "直接恢复",
        13: "跟踪恢复",
    }.get(int(r.reason), "")
    if r.liftUsed:
        note = "升降观测"
    if r.replayed > 0:
        note += (" · " if note else "") + f"重算前 {int(r.replayed)} 帧"
    return dict(cost=cost, note=note)


def page(results):
    notes = [
        (
            "草坡恢复",
            "wide/base",
            "wide/wait",
            "左右两种方法都遮住了两侧较宽区域。287.1 秒外圈已经有角度，287.2 秒才拿到下一次朝向确认。切到后台实测可以看到计算延迟。",
        ),
        (
            "急俯缺帧",
            "clear/base",
            "adapt/wait",
            "每五帧丢一帧，急俯关键运动仍会丢失。可以切到后台实测，比较保留主画面后再补回增量的效果。",
        ),
        (
            "转镜缺帧",
            "skip/wait",
            "adapt/wait",
            "相同缺帧时刻。比较只认固定时间间隔与按真实时间间隔配对。两种均以已到达的图像计算。",
        ),
        (
            "下降延迟",
            "clear/four",
            "clear/hold4",
            "两边都把额外观测延迟四帧。绿色方法还要检查连续升降测量是否一致、位置是否新鲜、横向坐标与朝向是否稳定。",
        ),
        (
            "升高延迟",
            "clear/four",
            "clear/hold4",
            "固定延迟四帧时，旧观测通常会在新观测到达前失效。连续验证只在有足够依据时延长使用时间。",
        ),
    ]
    data = []
    for (title, left, right, note), index in zip(notes, [4, 1, 0, 2, 3]):
        k, lo, hi, _, focus, _ = SCENES[index]
        group = "slope" if k == "M" else "field"
        marks = {t: xy.tolist() for g, t, xy in references(k) if g == group}
        for ph in ["grass"] if k == "M" else ["check", "adjacent"]:
            for t, _, xy in extra(ph):
                marks[t] = xy.tolist()
        rows = []
        for t in range(round(lo * 60), min(round(hi * 60), round(RANGES[k][-1][1] * 60) + 1), 2):
            if not (OUT / "sequences" / f"{k}{t}.jpg").is_file():
                raise FileNotFoundError((k, t))
            rows.append(
                dict(
                    t=t,
                    ref=marks.get(t),
                    telemetry={id: diagnostic(id, k, t) for id in METHODS},
                    values={id: value(id, k, t) for id in METHODS},
                )
            )
        start = round((focus - lo) * 30)
        if not rows[start]["ref"]:
            raise ValueError(title)
        data.append(
            dict(k=k, frame=start, title=title, old=left, candidate=right, note=note, rows=rows)
        )
    tpl = (HERE.parent / "general" / "continuous.html").read_text(encoding="utf8")
    tpl = tpl.replace("空间锚点 · 连续回放", "空间锚点 · 延迟与恢复")
    for token, new in [
        ('href="index.html">上轮逐帧对照', 'href="online.html">上轮单遍对照'),
        ("位置与跟随表现", "五段短片的 80 个追加标注"),
        ("移动 P50 / P90", "草坡命中"),
        (
            "let info=stats.development[key].all,m=stats.badge[key]?.move",
            "let info=stats[key].extra,m=stats[key].grass[4]",
        ),
        ("(m?m[2].toFixed(1)+' / '+m[3].toFixed(1):'—')", "(m+' / 14')"),
        (
            "+'　视场 '+f.toFixed(1)+'°'",
            "+(p===null?'':'　俯仰 '+p.toFixed(1)+'°')+(f>0?'　沿用 1 帧':'')",
        ),
    ]:
        if tpl.count(token) != 1:
            raise ValueError(token)
        tpl = tpl.replace(token, new)
    tpl = (
        tpl[: tpl.index("<p>位置取五段")]
        + """<p>各行的输入条件不同。原图仅用于观察，遮挡实验先将指定区域置黑再估计。白圈是人工标注。</p>
<p>后台实测按 30 Hz 供帧，只用当次显示截止前已完成的结果。逾期至多沿用一帧，位置超过 200 毫秒或朝向超过 100 毫秒时不显示。等间隔和实际间隔配对均以同步计算结果隔离缺帧影响。</p>
<p>误差按原始 2560 × 1440 画面计算，分位数只计有投影的时刻。每段有连续标注，不能当作独立样本。页面回放已保存的结果。</p>"""
        + tpl[tpl.index("</main>") :]
    )
    tpl = tpl.replace(
        '<p id="context">',
        '<div id="lat" style="display:flex;justify-content:space-between;gap:15px;font-size:14px;margin:10px 2px;color:#afcadd"></div><p id="context">',
    )
    tpl = tpl.replace(
        " by('shot').src=cache[frame].src",
        """ by('shot').src=cache[frame].src
 by('lat').innerHTML=opts().map((key,i)=>{
   let v=r.telemetry[key], line=v.cost===null?(key.startsWith('clear/')&&key!=='clear/base'?'模拟延迟 4 帧':'同步对照'):('当帧耗时 '+v.cost.toFixed(1)+' ms')
   if(v.cost!==null&&v.cost>1000/30)line+=' · 超过一帧'
   if(v.note)line+=' · '+v.note
   return '<span style="color:'+col[i]+'">'+line+'</span>'
 }).join('')""",
    )
    tpl = tpl.replace(
        "__JSON__", json.dumps([METHODS, data, results], ensure_ascii=False, allow_nan=False)
    )
    (OUT / "latency.html").write_text(tpl, encoding="utf8")
    print(
        len(data),
        "scenes",
        len(METHODS),
        "methods",
        sum(len(s["rows"]) for s in data),
        "frames",
        data[0]["frame"],
    )


if __name__ == "__main__":
    results = {k: presented(k) for k in METHODS}
    report = {"presented": results, "clock": {label: wall(label) for label in LIVE}}
    for label in ["primary", "clear", "wide", "arcs", "gap", "skip", "holes", "adapt", *LIVE]:
        modes = ["base", "wait", "hold"] if label in LIVE else list(policies)
        report[label] = {k: evaluate_case(label, k) for k in modes}
    (OUT / "latency.json").write_text(
        json.dumps(report, indent=2, allow_nan=False, ensure_ascii=False), encoding="utf8"
    )
    page(results)
    for k in results:
        print(k, results[k]["extra"])
    for lab, v in report["clock"].items():
        print(lab, v["ready_ms"], v["over33"])
