"""Offline checks for the separately built, opt-in profiling CoreHost."""
import json
import sys
from pathlib import Path

root = Path(sys.argv[1])
files = list(root.glob("core-*.jsonl"))
assert files
for file in files:
    raw = file.read_text(encoding="utf-8-sig")
    assert ":\\" not in raw and "0x" not in raw
    records = [json.loads(line) for line in raw.splitlines()]
    assert records[0]["stage"] == "core-start"
    assert records[-1]["stage"] == "core-exit"
    for r in records:
        assert not (r["dropped"] or r["trackingFailures"] or r["mappingErrors"])
        p = r["profile"]
        assert not p["missed"] and not p["queryErrors"]
        assert sum(p["private"].values()) == p["privateResident"] > 0
        assert not p["overlaps"] and p["heapWalkError"] == 0, p["heapWalkError"]
        assert p["private"]["mat"] == sum(o["privateResident"] for o in r["owners"].values())
        assert p["sampledBytes"] >= sum(a["bytes"] for a in p["smallSample"])
        assert p["heapCount"] >= p["otherHeapHandlesLocated"] + 1
        assert p["allocated"] >= p["freed"] and p["created"] >= p["released"]
        assert p["heapCount"] > 0 and p["elapsedUs"] > 0
        assert sum(t["resident"] for t in p["sites"]) + p["otherSites"] == p["private"]["cpp"]
        assert all(0 <= t["resident"] <= t["bytes"] for t in p["sites"])
    symbols = json.loads((root / ("sources-" + str(records[0]["pid"]) + ".json")).read_text(encoding="utf-8-sig"))
    assert not symbols["error"] and symbols["resolved"] > 0
    assert all(":\\" not in x and "0x" not in x for x in symbols["sites"].values())
    if "--probe" in sys.argv:
        held = next(r["profile"] for r in records if r["stage"] == "probe-held")
        after = next(r["profile"] for r in records if r["stage"] == "probe-freed")
        assert held["private"]["mat"] >= 4 * 1024**2
        assert held["private"]["cpp"] >= 8 * 1024**2
        site = next(t for t in held["sites"] if t["bytes"] >= 8 * 1024**2)
        source = symbols["sites"][str(site["id"])]
        assert "ProfileFixture" in source and ".cpp:" in source, source
        assert after["private"]["cpp"] < held["private"]["cpp"] - 7 * 1024**2
        assert after["private"]["mat"] == 0
        print("resolved", source[:200])
    costs = sorted(r["profile"]["elapsedUs"] for r in records)
    print("PASS", len(records), "snapshots, resolved", symbols["resolved"], "sites, median/max us", costs[len(costs)//2], costs[-1])
