#!/usr/bin/env python3
"""Compare the three Iris GLBs at identical camera positions and animation ticks."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

if __package__:
    from . import genesis_regression as regression
else:
    import genesis_regression as regression


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=regression.BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    parser.add_argument("--out", type=Path, default=Path("build/gltf-comparison"))
    parser.add_argument("--player", type=Path, default=regression.REPO_ROOT / "build/bin/genesis_player")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out.resolve()))
    assets = regression.REPO_ROOT / "assets"
    scene = json.loads((assets / "scenes/gltf_import_lab.scene.json").read_text())
    nodes = {node["name"]: node for node in scene["entities"]}
    model = nodes["02 / Draco"]
    nodes["Reference Camera"]["transform"]["position"] = [0, 0, 3.5]
    scene["entities"] = [nodes[name] for name in ("Reference Camera", "Key", "Rim", "02 / Draco", "Backdrop")]
    report = {"backend": args.backend, "models": {}, "failures": []}
    originals = {}
    for codec in ("raw", "draco", "meshopt"):
        path = f"models/iris_{codec}.glb"
        model["mesh"]["model"] = path
        target = run / f"{codec}.scene.json"
        regression.write_json(target, scene)
        result = {"glb_bytes": (assets / path).stat().st_size}
        report["models"][codec] = result
        for pose, samples in (("twist", 90), ("petals", 210)):
            folder = run / f"{codec}-{pose}"
            folder.mkdir()
            config = argparse.Namespace(target=target, assets=assets, player=args.player.resolve(),
                                        width=960, height=540, seed=42, warmup=30, samples=samples)
            frame = regression.measure(config, args.backend, folder)
            image = folder / (args.backend + ".png")
            if frame["blank"]:
                raise RuntimeError(f"Blank capture at {image}")
            if codec == "raw":
                originals[pose] = image
            diff = regression.visual(originals[pose], image, folder / "diff.png", regression.DEFAULTS)
            result[pose] = dict(tick=frame["tick"], **diff)
            if diff["failures"]:
                report["failures"].append(f"{codec}-{pose}")
            print(codec, pose, "SSIM", round(diff["ssim"], 6), "max RGB delta", diff["worst"])
    # Matching empty or static scenes cannot establish animation parity.
    motion = regression.visual(originals["twist"], originals["petals"], run / "motion.png", regression.DEFAULTS)
    if motion["changed_pct"] < 1:
        report["failures"].append("no visible morph")
    regression.write_json(run / "report.json", report)
    print(run / "report.json")
    return int(bool(report["failures"]))


if __name__ == "__main__":
    sys.exit(main())
