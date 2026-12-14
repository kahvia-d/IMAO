"""Build a network-free guide workload from a read-only cache. Never store account data."""
import argparse
import hashlib
import json
import re
from pathlib import Path
from urllib.parse import urlsplit

MAX_IMAGE = 12 * 1024 * 1024


def materialize(cache, target):
    target.mkdir(parents=True, exist_ok=True)
    items, plain, seen = [], [], set()
    missing = 0
    for entry in sorted((cache / "details").glob("*.json")):
        if not re.fullmatch(r"\d+-\d+", entry.stem):
            continue
        if entry.stat().st_size > 2 * 1024 * 1024 + 1024:
            raise ValueError("oversized cache entry")
        data = json.loads(entry.read_bytes())["response"]["data"]
        if f"{data['stateId']}-{data['id']}" != entry.stem:
            raise ValueError("guide identity mismatch")
        content = data["content"]
        row = dict(StateId=int(data["stateId"]), PointId=str(data["id"]),
                   Name=data.get("name") or "收集物攻略", Description=content.get("description") or "",
                   Pictures=[])
        urls = content.get("picturesUrl") or []
        if not urls:
            plain.append(row)
            continue
        for url in list(dict.fromkeys(urls))[:40]:
            parsed = urlsplit(url)
            if (parsed.scheme != "https" or parsed.username is not None or parsed.port not in (None, 443)
                    or not (parsed.hostname or "").endswith(".kurobbs.com") and parsed.hostname != "kurobbs.com"):
                raise ValueError("untrusted image URL")
            key = hashlib.sha256(url.encode()).hexdigest().upper()
            src = cache / "images" / (key + ".image")
            if not src.exists():
                missing += 1
                continue
            if not 0 < src.stat().st_size <= MAX_IMAGE:
                raise ValueError("invalid image size")
            pixels = src.read_bytes()
            ext = next((ext for signature, ext in [(b"\x89PNG\r\n\x1a\n", "png"), (b"\xff\xd8\xff", "jpg"),
                                                   (b"GIF8", "gif"), (b"RIFF", "webp")]
                        if pixels.startswith(signature)), None)
            if not ext:
                raise ValueError("unrecognized cached image")
            name = hashlib.sha256(pixels).hexdigest() + "." + ext
            if name not in seen:
                (target / name).write_bytes(pixels)
                seen.add(name)
            row["Pictures"].append(name)
        if row["Pictures"]:
            items.append(row)

    if not items:
        raise ValueError("no usable cached pictures, cannot measure picture performance")
    items.sort(key=lambda x: -len(x["Pictures"]))
    cases = items[:100]
    cases += plain[:100-len(cases)]
    real = len(cases)
    for i in range(real, 100):
        cases.append(dict(StateId=1, PointId=f"9000000000000000{i:03}", Name="离线排版样例",
                          Description=["", "从传送点出发，沿山脊向东，抵达下层后回头查看。", "上层入口\n下层通道，注意高度差。\n"*36][i % 3],
                          Pictures=[]))
    if len({(row["StateId"], row["PointId"]) for row in cases}) != 100:
        raise ValueError("expected 100 distinct guide selections")
    payload = json.dumps(cases, ensure_ascii=False, separators=(",", ":")).encode()
    (target / "guides.json").write_bytes(payload)
    print(f"real={real} illustrated={min(100,len(items))} unique_files={len(seen)} "
          f"synthetic={100-real} missing_images={missing} manifest_sha256={hashlib.sha256(payload).hexdigest()}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("cache", type=Path)
    parser.add_argument("target", type=Path)
    args = parser.parse_args()
    materialize(args.cache, args.target)
