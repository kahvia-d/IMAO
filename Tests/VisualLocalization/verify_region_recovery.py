"""Exercise independent visual checks at a recently named region, using local images."""
import argparse
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--native", type=Path, default=ROOT / "x64/Release/IMaoVisualRegression.exe")
    p.add_argument("--snapshot", required=True, type=Path)
    p.add_argument("--image", type=Path, help="Optional local Darkplain screenshot, never a second observation")
    p.add_argument("--output", required=True, type=Path)
    args = p.parse_args()
    folder = args.output.resolve()
    folder.mkdir(parents=True)
    local = folder / "local"
    local.mkdir()
    data = json.loads(Path(__file__).with_name("20261214-readout-windows.json").read_text(encoding="utf-8"))
    data["resourceSnapshot"] = str(args.snapshot.resolve(strict=True))
    for sample in data["samples"]:
        sample["namedRegion"] = 1
    # A wrong scene on two successive frames must not create a position.
    for base in data["samples"][:2]:
        data["samples"].append(dict(id="wrong-region-" + base["id"], session="other",
                                    image=base["image"], worldHint=base["worldHint"],
                                    projectAllScenes=True, namedRegion=7))
    if args.image:
        for name, scene, x in (("darkplain", 7, 1455), ("wrong-plane", 1, 1455), ("mirror", 7, -1455)):
            data["samples"].append(dict(id=name, session=name, namedRegion=scene,
                                        image=str(args.image.resolve(strict=True)), fullSnapshot=True,
                                        worldHint=dict(x=x, y=768), projectAllScenes=True))
    spec, report = folder / "input.json", folder / "output.json"
    spec.write_text(json.dumps(data), encoding="utf-8")
    env = dict(os.environ, LOCALAPPDATA=str(local), APPDATA=str(local),
               PATH=str(ROOT / "x64/Release") + os.pathsep + os.environ["PATH"])
    with (folder / "native.log").open("wb") as log:
        subprocess.run([args.native.resolve(), ROOT, spec, report], env=env, cwd=ROOT,
                       stdout=log, stderr=subprocess.STDOUT, timeout=120, check=True)
    rows = json.loads(report.read_text(encoding="utf-8-sig"))["samples"]
    if [r["id"] for r in rows] != [x["id"] for x in data["samples"]]:
        raise SystemExit("Missing or reordered observations")
    for row in rows:
        actual = row.get("regionProbe")
        if actual is None:
            raise SystemExit(f"{row['id']}: no independent terrain check recorded")
        hit = row["id"] in ("all-scenes-first", "all-scenes-confirm", "darkplain")
        if actual["matched"] != hit or actual["confirmed"] != (row["id"] == "all-scenes-confirm"):
            raise SystemExit(f"{row['id']}: unexpected named-region result {actual}")
        print(row["id"], actual)


if __name__ == "__main__":
    main()
