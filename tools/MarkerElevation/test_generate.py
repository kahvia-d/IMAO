"""Synthetic audit rows for spatial anchors. No game installation required."""
import csv
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

from generate import generate, render_positions


def chest(**changes):
    return {"点位编号": "ID 1", "地图编号": "8", "国家编号": "5", "类型编号": "qzx_01",
            "楼层编号": "", "X": "100", "Y": "200", "候选Z": "382", "场景实体编号": "77",
            "匹配情况": "放宽至 10 米待核", "匹配依据": "收集道具类型及品质", "XY距离（米）": "10",
            "同类实体数": "1", "其中有Z": "1", "备注": ""} | changes


class ChestAnchors(unittest.TestCase):
    def audit(self, *rows):
        with TemporaryDirectory() as directory:
            path = Path(directory) / "audit.csv"
            with path.open("w", encoding="utf-8", newline="") as f:
                writer = csv.DictWriter(f, fieldnames=chest().keys())
                writer.writeheader()
                writer.writerows(rows)
            anchors = {}
            heights = generate(path, anchors)
            return heights, anchors

    def test_ten_meters_inclusive_for_all_four_grades(self):
        for grade in ("qzx_01", "qzx_02", "qzx_03", "qzx_04"):
            with self.subTest(grade=grade):
                heights, anchors = self.audit(chest(类型编号=grade))
                self.assertIn("Q::Near", heights)
                xyz = render_positions(anchors, {(8, 77): dict(x=106., y=208., z=382.)})
                self.assertIn("{106.0,208.0,382.0}", xyz)
                # A rounded report at the boundary cannot admit an entity beyond 10 m.
                with self.assertRaises(ValueError):
                    render_positions(anchors, {(8, 77): dict(x=106., y=208.000001, z=382.)})

    def test_exclusions_and_existing_close_match(self):
        for change in (dict(类型编号="cx_01"), dict(类型编号="qzx_05"), dict(同类实体数="2"),
                       dict(匹配依据="类型推断"), dict(备注="特殊重力"), dict(备注="可能移动"),
                       dict(备注="类型待核对"), dict(备注="10 米内另有同类实体高差至少 8 米")):
            with self.subTest(change=change):
                heights, anchors = self.audit(chest(**change))
                self.assertNotIn("Q::Near", heights)
                self.assertFalse(anchors)
        close = chest(匹配情况="2 米内唯一", 同类实体数="2", 其中有Z="2")
        close["XY距离（米）"] = "2"
        self.assertIn("Q::Near", self.audit(close)[0])

    def test_reverse_match_includes_unassigned_points_of_the_same_grade(self):
        other = chest(点位编号="ID 2", 候选Z="", 场景实体编号="", X="109", 匹配情况="对应关系有歧义")
        entity = {(8, 77): dict(x=110., y=200., z=382.)}
        _, anchors = self.audit(chest(), other)
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            render_positions(anchors, entity)
        for change in (dict(类型编号="qzx_02"), dict(地图编号="9")):
            _, anchors = self.audit(chest(), other | change)
            self.assertIn("{110.0,200.0,382.0}", render_positions(anchors, entity))


if __name__ == "__main__":
    unittest.main()
