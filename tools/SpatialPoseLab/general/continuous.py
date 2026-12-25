"""Build a local, scrub-capable comparison of the selected time windows."""

import json
from pathlib import Path
from functools import lru_cache
import numpy as np
from audit import PICK, OLDER
from measure import OUT, GOALS, read, references, pixel
from sequences import SCENES

LABELS = {
    "hud": "存档版 · 读取仪表",
    "bridge-guarded": "无仪表 · 速度选档",
    OLDER: "无仪表 · 上轮视觉方案",
    "pool-coast": "镜头投票与运动核验",
    PICK: "连续估焦与帧间补偿",
    "ease-pivot": "再加位置滤波",
    "ease-pivot-compass": "再加位置与朝向滤波",
}
NOTES = [
    "A · 21:09:45　观察转身时两种标记的横向移动。白色虚线取自原生宝箱图标，竖直位置不能据此判断。",
    "A · 21:09:45　角色转向时，位置读数和朝向更新频率不同。可以逐帧查看预测点的跳动与回正。",
    "A · 21:09:45　近静止对照。两种方案的标记可能重叠。移动平稳不代表标记中心一定更准确。",
    "Q · 00:05:07　比较直飞时的镜头选择。部分时刻旧方案没有投影，图中也会留空。",
    "N · 02:26:36　急速下压后仍有俯角残差。切换存档版可以看到仪表在这里有帮助。",
    "M · 10:29:35　存档版在草坡上读到了错误的仪表俯角。关闭仪表就有改善，不能把这部分收益算作滤波贡献。",
]


@lru_cache(None)
def inputs(tag, k):
    a = read(tag, k)
    return a, np.maximum.accumulate(np.where(a.h >= 0, np.arange(len(a)), 0))


def position(tag, k, i, group):
    a, previous = inputs(tag, k)
    j = np.searchsorted(a.t, i)
    if a.t[j] != i:
        raise ValueError((tag, k, i))
    r = a[j]
    old = a[previous[j]]
    point = pixel(r, GOALS[group], old.h) if i - old.t <= 6 else None
    return [
        *([None, None] if point is None else np.round(point, 2).tolist()),
        None if r.follow == -999 else round(float(r.follow), 2),
        round(float(r.ofov), 2),
    ]


def build():
    tr = np.genfromtxt("out/pan-root/track.csv", names=True, delimiter=",").view(np.recarray)
    scenes = []
    for j, (k, start, end, title) in enumerate(SCENES):
        group = {"A": "ground", "Q": "flight", "N": "field", "M": "slope"}[k]
        refs = {t: xy.tolist() for g, t, xy in references(k) if g == group}
        rows = []
        for i in range(round(start * 60), round(end * 60), 2):
            if not (OUT / "sequences" / f"{k}{i}.jpg").is_file():
                raise IOError((k, i))
            cx = float(tr.cx[i]) if k == "A" and tr.chest[i] >= 0.86 else None
            rows.append(
                dict(t=i, cx=cx, ref=refs.get(i), values={tag: position(tag, k, i, group) for tag in LABELS})
            )
        scenes.append(
            dict(
                k=k,
                title=title,
                rows=rows,
                note=NOTES[j],
                frame=[0, 0, 0, 36, 84, 42][j],
                old="hud" if k == "M" else OLDER,
                candidate="ease-pivot-compass" if k == "A" else PICK,
            )
        )
    details = json.loads((OUT / "audit.json").read_text())
    data = json.dumps([LABELS, scenes, details], ensure_ascii=False, allow_nan=False)
    html = Path(__file__).with_suffix(".html").read_text(encoding="utf8")
    assert html.count("__JSON__") == 1
    (OUT / "continuous.html").write_text(html.replace("__JSON__", data), encoding="utf-8")
    print(len(scenes), "sequences", sum(len(x["rows"]) for x in scenes), "frames")


if __name__ == "__main__":
    build()
