"""Build a separate continuous comparison. Uses existing local footage only."""

import json
from pathlib import Path
import argparse
from measure import references, OUT
from settle import SOURCE
from continuous import position
from rays_audit import NEW, extra

LABELS = {
    SOURCE: "上轮无仪表",
    "hud": "存档版 · 读仪表",
    "ray-both": "外圈转动与升降",
    "ray-consensus": "增加重复确认",
    "ray-chain": "再接续升降俯角",
    "ray-parallax": "再扣除前移影响",
    NEW: "本轮 · 加入横移校正",
    "mask-" + NEW: "本轮 · 遮住两侧",
}
SCENES = [
    (
        "N",
        263.8,
        266.4,
        "急转下俯",
        266,
        "04:26　观察上方目标。横向转镜提供了额外的俯角测量。白圈表示人工标注，橙色箭头是录像原有的方向提示。",
    ),
    (
        "N",
        223.2,
        226.2,
        "连续下压",
        226,
        "03:46　镜头连续下压后，角色仍在向前移动。切换“再接续升降俯角”可单独观察前移补偿的作用。",
    ),
    (
        "N",
        34.5,
        38.5,
        "垂直下降",
        37,
        "00:37　右侧空地上的红色目标。旧方案在快速升降时停止显示，新观测需要多个时间跨度的地物运动支持。留空表示当前没有足够证据。",
    ),
    (
        "N",
        141,
        144.3,
        "垂直上升",
        143,
        "02:23　地面目标靠近左侧仪表。相机估计未读取仪表。选择“本轮 · 遮住两侧”可比较移除相邻地物的影响。",
    ),
    (
        "M",
        285,
        289.5,
        "草坡横移",
        288,
        "04:48　10:29 录像。近处草坡随横移掠过。先选“再扣除前移影响”，再看本轮校正。这里仍有明显偏差。",
    ),
    (
        "N",
        383.5,
        386.5,
        "徒步残差",
        385,
        "06:25　人物停下后，目标依旧偏低。这里没有强转镜或持续升降，两个标记基本重合。",
    ),
]


def build():
    rows_by_clip = {}
    for k in "NM":
        g = "field" if k == "N" else "slope"
        marks = {i: pt.tolist() for label, i, pt in references(k) if label == g}
        for phase in ["check", "adjacent"] if k == "N" else ["grass"]:
            for i, seg, xy in extra(phase):
                assert i not in marks
                marks[i] = xy.tolist()
        rows_by_clip[k] = marks
    data = []
    for k, lo, hi, title, focus, note in SCENES:
        rows = []
        for t in range(round(lo * 60), round(hi * 60), 2):
            path = OUT / "sequences" / f"{k}{t}.jpg"
            if not path.is_file():
                raise FileNotFoundError(path)
            values = {tag: position(tag, k, t, "field" if k == "N" else "slope") for tag in LABELS}
            rows.append(dict(t=t, ref=rows_by_clip[k].get(t), values=values))
        start = round((focus - lo) * 30)
        assert rows[start]["ref"]
        data.append(
            dict(k=k, frame=start, title=title, rows=rows, old=SOURCE, candidate=NEW, note=note)
        )
    scores = json.loads((OUT / "rays-audit.json").read_text())["results"]
    payload = json.dumps([LABELS, data, scores], ensure_ascii=False, allow_nan=False)
    base = (Path(__file__).with_name("continuous.html")).read_text(encoding="utf8")

    def change(old, new):
        nonlocal base
        if base.count(old) != 1:
            raise ValueError(old)
        base = base.replace(old, new)

    base = base.replace("空间锚点 · 连续回放", "空间锚点 · 转镜与升降")
    change('href="index.html">上轮逐帧对照', 'href="continuous.html">上轮连续对照')
    change("位置与跟随表现", "位置与可见性")
    change("移动 P50 / P90", "追加标注命中")
    change(
        "let info=stats.development[key].all,m=stats.badge[key]?.move",
        "let info=stats[key].all,m=stats[key].check[4]+stats[key].adjacent[4]+stats[key].grass[4]",
    )
    change("(m?m[2].toFixed(1)+' / '+m[3].toFixed(1):'—')", "(m+' / 80')")
    change("+'　视场 '+f.toFixed(1)+'°'", "+(p===null?'':'　俯仰 '+p.toFixed(1)+'°')")
    l = base.index("<p>位置取五段")
    r = base.index("</main>", l)
    base = (
        base[:l]
        + """<p>前 3 列汇总五段录像的 249 个标注时刻。位置误差取成功投影到人工中心的像素距离。缺失计入总数，分位数只统计可见点。</p>
<p>末列统计追加 80 个时刻中误差小于 100 像素的次数。样本集中在同一批转镜、升降和横移，彼此相关。另有一段徒步录像，成绩单列在报告中。</p>
"""
        + base[r:]
    )
    change("__JSON__", payload)
    (OUT / "angles.html").write_text(base, encoding="utf8")
    print("angles", len(data), "sequences", sum(len(s["rows"]) for s in data), "frames")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--capture", action="store_true")
    if parser.parse_args().capture:
        import sequences

        sequences.SCENES = [v[:4] for v in SCENES]
        sequences.capture()
    build()
