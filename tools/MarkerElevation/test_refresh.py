"""Synthetic scene and catalogue fixtures. No local game installation needed."""
import json
import unittest
from dataclasses import replace
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

import generate
import refresh
from matching import Point, match, write_audit


def plant():
    return Point("1586165675790778368", 8, 5, "42601690", "“海底谭”", "采集物", "", 1, -0.1, 0)


def entity(x=0, **changes):
    return dict(kind="Collect_SBS11", name="海底谭_1", x=x, y=0, z=8.75, defaultZ=False) | changes


class ElevationRefresh(unittest.TestCase):
    def test_confirmed_bounty_name_still_requires_a_unique_close_placement(self):
        p = replace(plant(), type_id="94", category="地图探索", name="怪客悬赏令")
        kind = "branch4.0_21_CollectiblesDetection_2"
        label = "TsEntity_4_0_怪人通缉令碎片"
        key = (8, 7)
        with TemporaryDirectory() as tmp:
            audit = Path(tmp) / "audit.csv"
            for name, x, exact in ((label, 0, True), (label + "11", 1.9, True),
                                   (label + "2", 1.91, False), (label + "标记", 0, False)):
                with self.subTest(name=name, x=x):
                    scene = {key: entity(x, kind=kind, name=name)}
                    self.assertEqual(write_audit(audit, [p], scene), 1)
                    anchors = {}
                    generate.generate(audit, anchors)
                    self.assertEqual(key in anchors, exact)
                    if exact:
                        self.assertIn(p.id, generate.render_positions(anchors, scene))
            for scene in ({key: entity(kind="Quest001", name=label)},
                          {key: entity(kind=kind, name=label, defaultZ=True)},
                          {key: entity(kind=kind, name=label), (8, 8): entity(kind=kind, name=label + "2")}):
                self.assertFalse(match([p], scene)[1])

    def test_two_way_uniqueness_and_absent_z(self):
        p = plant()
        key = (8, 37)
        for points, entities in (
            ([p], {key: entity(defaultZ=True)}),
            ([p], {key: entity(), (8, 38): entity(1, defaultZ=True)}),
            ([p, replace(p, id="2", x=1)], {key: entity()}),
            ([p], {(900, 37): entity()}),
            ([p], {key: entity(name="海底谭_底座")}),
            ([p], {key: entity(x=9.901)}),
        ):
            self.assertFalse(match(points, entities)[1])
        for x, limit in [(1.9, 2), (9.9, 10)]:
            matches = match([p], {key: entity(x=x, z=0)})[1]
            self.assertEqual(matches[p.id][0], limit)

    def test_exact_and_inferred_evidence_are_distinct(self):
        p = plant()
        bounty = replace(p, id="2", type_id="94", category="地图探索", name="怪客悬赏令")
        cave = replace(bounty, id="3", type_id="FCRK", name="分层入口")
        objects = {(8, 1): entity(), (8, 2): entity(name="怪人通缉令碎片8",
                                                  kind="branch4.0_21_CollectiblesDetection_2"),
                   (8, 3): entity(kind="Quest001", name="试验洞口标记")}
        with TemporaryDirectory() as tmp:
            audit = Path(tmp) / "audit.csv"
            self.assertEqual(write_audit(audit, [p, bounty, cave], objects), 3)
            anchors = {}
            result = generate.generate(audit, anchors)
            self.assertEqual(result.count("Q::Approximate"), 2)
            self.assertEqual(list(anchors), [(8, 1)])
            self.assertIn(p.id, generate.render_positions(anchors, objects))

    def test_patch_without_readable_location_invalidates_base(self):
        with TemporaryDirectory() as tmp:
            base, patch_file = Path(tmp) / "base", Path(tmp) / "patch"
            base.touch()
            patch_file.touch()
            with patch.object(refresh, "directory", side_effect=[
                    ({(8, 1): 1, (8, 2): 2}, None, 0), ({(8, 1): 1}, None, 0)]), \
                    patch.object(refresh, "plain_record", side_effect=[b"a", b"b", None]), \
                    patch.object(refresh, "placement", return_value=entity()):
                records = refresh.read_entities([plant()], [base, patch_file])
            self.assertEqual(set(records), {(8, 2)})

    def test_catalogue_names_and_stale_or_swapped_tables(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for f, data in {
                "manifest.json": dict(aliases={}, states=[dict(state=8, points=1)]),
                "catalogs/catalog-8.json": [
                    dict(name="敌人", children=[dict(id="38", children=[dict(id="38", name="标签")])]),
                    dict(name="探索", children=[dict(id="38", name="烬潮之梦·终末", tableName="大地图-地图探索")])],
                "states/state-8.json": [dict(id="38", name="套装", location=[dict(
                    id=plant().id, typeId="38", stateId=8, countryId=5, x=100, y=-200, floorId="", gravityType=1)])],
            }.items():
                (root / f).parent.mkdir(exist_ok=True)
                (root / f).write_text(json.dumps(data), encoding="utf-8")
            p, = refresh.catalogue(root)
            self.assertEqual((p.name, p.category, p.x, p.y), ("烬潮之梦·终末", "地图探索", 1, -2))
            tables = {"MarkerElevation.inc": "z", "AnchorPositions.inc": "xyz"}
            for name, text in tables.items():
                (root / name).write_text(text, encoding="utf-8")
            receipt = dict(patch="fixture", points=1, heights=1, anchors=1,
                           inputSha256=refresh.fingerprint([p]), rulesSha256=refresh.rules_digest(),
                           tables={k: refresh.digest(v) for k, v in tables.items()})
            refresh.verify([p], receipt, root)
            for change in (dict(x=1.1), dict(floor="3"), dict(type_id="39"), dict(gravity=2)):
                with self.assertRaisesRegex(ValueError, "inputs changed"):
                    refresh.verify([replace(p, **change)], receipt, root)
            (root / "AnchorPositions.inc").write_text("old", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Stale elevation"):
                refresh.verify([p], receipt, root)


if __name__ == "__main__":
    unittest.main()
