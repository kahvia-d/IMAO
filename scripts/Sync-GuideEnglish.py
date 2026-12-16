"""Export missing guide text for offline translation or merge reviewed JSONL entries."""
import argparse
import hashlib
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
PACK = ROOT / "IMao-WinUI/Languages/en-US/guides.json"
STATES = ROOT / "Assets/KuroMap/states"


def normalize(source):
    # Same byte sequence as GameText.Guide and DisplayLanguage::Guide.
    return source.strip(" \t\r\n\f\v").replace("\r\n", "\n").replace("\r", "\n")


def digest(source):
    return hashlib.sha256(normalize(source).encode("utf-8")).hexdigest().upper()


def catalog(states):
    sources = {}
    for path in sorted(states.glob("state-*.json")):
        for group in json.loads(path.read_bytes()):
            for point in group.get("location", []):
                text = normalize(point.get("description") or "")
                if text:
                    sources[digest(text)] = text
    if not sources:
        raise ValueError("No guide descriptions found")
    return sources


def merge(entries, sources, edits):
    seen = set()
    for row in edits:
        key = row["sha256"]
        if key in seen or key != digest(row["source"]) or key not in sources:
            raise ValueError(f"Duplicate, stale or invalid source digest {key}")
        seen.add(key)
        text = row["english"]
        if not isinstance(text, str) or not text.strip() or "\0" in text:
            raise ValueError(f"Missing or invalid translation for {key}")
        entries[key] = text.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--states", type=Path, default=STATES)
    parser.add_argument("--pack", type=Path, default=PACK)
    actions = parser.add_mutually_exclusive_group()
    actions.add_argument("--export", type=Path, help="Write new or changed text to a new JSONL file")
    actions.add_argument("--merge", type=Path, help="Merge completed JSONL entries")
    args = parser.parse_args()
    sources = catalog(args.states)
    entries = json.loads(args.pack.read_bytes()) if args.pack.exists() else {}
    if args.merge:
        with args.merge.open(encoding="utf-8-sig") as edits:
            merge(entries, sources, (json.loads(line) for line in edits if line.strip()))
        temporary = args.pack.with_suffix(".json.tmp")
        with temporary.open("x", encoding="utf-8", newline="\n") as output:
            json.dump(entries, output, ensure_ascii=False, indent=2, sort_keys=True)
            output.write("\n")
        temporary.replace(args.pack)
    missing = sorted(key for key in sources if not entries.get(key, "").strip())
    if args.export:
        with args.export.open("x", encoding="utf-8", newline="\n") as output:
            for key in missing:
                row = {"sha256": key, "source": sources[key], "english": ""}
                output.write(json.dumps(row, ensure_ascii=False) + "\n")
    print(f"Distinct source texts {len(sources)}, missing translations {len(missing)}")
    return 1 if missing and not (args.merge or args.export) else 0


if __name__ == "__main__":
    raise SystemExit(main())
