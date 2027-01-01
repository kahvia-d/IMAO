"""Match catalogue points to explicit local scene heights. All distances are in metres."""
import csv
import json
import math
import re
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path


# Audited kinds and display-name aliases, independent of any previous point IDs.
TYPES = json.loads(Path(__file__).with_name("entity-types.json").read_text(encoding="utf-8"))
MOVING = {"窃金指爪", "洄音石", "铛铛蟹", "海兔肉", "飞猎手", "伏霜虫"}


@dataclass(frozen=True)
class Point:
    id: str
    scene: int
    country: int
    type_id: str
    name: str
    category: str
    floor: str
    gravity: int
    x: float
    y: float


def enemy_match(name, kind, entity):
    if "monster" not in kind.lower() or ("梦魇" in entity) != ("梦魇" in name):
        return None
    if name == "埃巴尔V2·激光" and "爆破" in entity:
        return None
    if name == "毒冠贵族" and kind != "Monster_branch2.0_007":
        return None
    if name == "铁吼" and "仅护盾" in entity:
        return None
    if name == "流放者" and not ("流放者男" in entity or "流放者女" in entity):
        return None
    if name == "失航机鲨" and "仅" in entity:
        return None
    if "破损" not in name and any(part in entity for part in ("战损", "无部件", "破损")):
        return None
    alias = TYPES["enemy"].get(name)
    if ((alias and alias in entity) or (name == "嚣风戏猿" and "孢子远程捣蛋猿" in entity)
            or (name == "躁乱戏猿" and "孢子近战捣蛋猿" in entity)):
        return "敌人别名或形态推断"
    if not alias and name in entity:
        return "敌人同名"


def evidence(point, entity):
    kind, label = entity["kind"], entity["name"]
    name, category = point.name, point.category
    if category == "收集道具":
        if kind in TYPES["collectibles"].get(point.type_id, ()):
            return "收集道具类型及品质"
    elif category == "采集物":
        animal = name in {"海兔肉", "窃金指爪", "洄音石", "铛铛蟹"} and "animal" in kind.lower()
        if "底座" in label or ("collect" not in kind.lower() and not animal):
            return None
        if name.strip("“”") in label:
            return "采集实体同名"
        alias = TYPES["plant"].get(name)
        if (alias and alias in label) or (name == "寒地星苔" and "寒星地苔" in label):
            return "采集实体别名推断"
    elif category == "敌人":
        return enemy_match(name, kind, label)
    elif category == "地图探索":
        if name == "小型信标" and (kind in ("Teleport001", "Teleport2") or "传送_华表_小" in label):
            return "小型信标实体"
        if name == "中枢信标" and (kind in ("Teleport003", "Teleport3") or "传送_华表_大" in label):
            return "中枢信标实体"
        if (point.type_id == "94" and name == "怪客悬赏令" and
                kind == "branch4.0_21_CollectiblesDetection_2" and "怪人通缉令碎片" in label):
            # Confirmed map-to-scene identity. The optional digits are instance
            # numbers. A substring alone still only supplies a height candidate.
            if re.fullmatch(r"TsEntity_4_0_怪人通缉令碎片[0-9]*", label):
                return "怪客悬赏令对应怪人通缉令碎片"
            return "悬赏令碎片实体推断"
        if point.type_id == "FCRK" and name == "分层入口" and kind == "Quest001" and "洞口标记" in label:
            return "分层洞口标记推断"
        alias = TYPES["explore"].get(name)
        if alias and any(part in label for part in alias.split("|")):
            return "玩法专用实体推断"
    elif category in ("BOSS", "强敌"):
        if "monster" in kind.lower() and name in label and "梦魇" not in label:
            return "同名怪物"
    elif category == "NPC":
        if name in label and ("NPC" in kind or "交互" in label or "合成台" in label):
            return "同名设施或角色"
        if name == "留声珍藏" and "声骸_留声机" in label:
            return "留声机实体推断"
    elif category == "副本挑战":
        if name == "无音区" and ("SilenceAreaDoor_Outside" in kind or "中型无音区声弦" in label):
            return "无音区外门或声弦"
        if name == "梦魇聚落" and "梦魇聚落传送门_外侧" in label:
            return "聚落外门"


def cell(scene, x, y):
    return scene, math.floor(x / 10), math.floor(y / 10)


def neighbors(point):
    scene, x, y = cell(point.scene, point.x, point.y)
    for i in (-1, 0, 1):
        for j in (-1, 0, 1):
            yield scene, x+i, y+j


def match(points, entities):
    cells = defaultdict(list)
    for key, e in entities.items():
        cells[cell(key[0], e["x"], e["y"])].append(key)
    fits = {}
    for p in points:
        candidates = []
        for c in neighbors(p):
            for key in cells.get(c, ()):
                e = entities[key]
                distance = math.hypot(p.x - e["x"], p.y - e["y"])
                if distance <= 10 and (reason := evidence(p, e)):
                    candidates.append((distance, key, reason))
        fits[p.id] = candidates

    # Count every competitor, including points already assigned in the first
    # pass and entities missing an explicit Z. Never break ties by proximity.
    chosen = {}
    for limit in (2, 10):
        reverse = Counter(key for group in fits.values() for d, key, _ in group if d <= limit)
        for pid, group in fits.items():
            eligible = [c for c in group if c[0] <= limit]
            if pid in chosen or len(eligible) != 1:
                continue
            distance, key, reason = eligible[0]
            if reverse[key] == 1 and not entities[key]["defaultZ"]:
                chosen[pid] = (limit, distance, key, reason)
    return fits, chosen


def write_audit(path, points, entities):
    fits, chosen = match(points, entities)
    with path.open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow("大类 名称 点位编号 类型编号 地图编号 国家编号 楼层编号 X Y 匹配情况 候选Z XY距离（米） 场景实体编号 匹配依据 同类实体数 其中有Z 备注".split())
        for p in points:
            notes = []
            if p.gravity != 1:
                notes.append("特殊重力")
            if p.floor:
                notes.append("楼层未核对")
            if p.category in ("敌人", "BOSS", "强敌") or p.name in MOVING:
                notes.append("可能移动")
            if p.type_id in TYPES["unconfirmed"]:
                notes.append("类型待核对")
            candidates = fits[p.id]
            heights = [entities[k]["z"] for _, k, _ in candidates if not entities[k]["defaultZ"]]
            if p.id in chosen:
                limit, distance, key, reason = chosen[p.id]
                z = entities[key]["z"]
                if any(abs(h - z) >= 8 for h in heights):
                    notes.append("10 米内另有同类实体高差至少 8 米")
                status = "2 米内唯一" if limit == 2 else "放宽至 10 米待核"
                result = [status, round(z, 5), round(distance, 5), key[1], reason]
            else:
                status = "对应关系有歧义" if heights else "无显式 Z" if candidates else "无同类匹配或类型待确认"
                result = [status, "", "", "", ""]
            writer.writerow([p.category, p.name, "ID " + p.id, p.type_id, p.scene, p.country, p.floor,
                             p.x, p.y, *result, len(candidates), len(heights), "、".join(notes)])
    return len(chosen)
