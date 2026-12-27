#!/usr/bin/env python3
"""Compare separate and fused output using Camera Lab with identical geometry and lighting."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

if __package__:
    from . import genesis_pack, genesis_regression as reg
else:
    import genesis_pack
    import genesis_regression as reg

ASSETS = reg.REPO_ROOT / "assets"


def fixture(route, fused):
    scene = json.loads((ASSETS / "scenes/camera_lab.scene.json").read_text())
    render = scene["render"]
    render["fuse_output"] = fused
    if route == "composite":
        links = [(1, 1, 2, 0), (1, 0, 3, 0), (1, 0, 4, 0), (2, 0, 4, 1), (3, 0, 4, 2), (4, 0, 5, 0)]
        render["pipeline_graph"] = dict(name="AO + Bloom", nodes=[
            dict(id=1, type="scene_pass", pos=[20, 90]),
            dict(id=2, type="ssao", params=[.6, 1, 1, 1], pos=[270, 230]),
            dict(id=3, type="bloom", params=[.6, .3, .5, 1.1], pos=[270, 20]),
            dict(id=4, type="hdr_composite", params=[1, .32, .8, .36], mode=2, pos=[520, 90]),
            dict(id=5, type="viewport_output", params=[2.2, 0, 0, 0], mode=1, pos=[770, 90]),
        ], links=[dict(from_node=a, from_slot=b, to_node=c, to_slot=d) for a, b, c, d in links])
    scene["name"] = f"M2-2 {route} " + ("fused" if fused else "separate")
    return scene


def package(scene, file):
    entry = "scenes/post.scene.json"
    assets = {scene["environment"]["hdr"]}
    assets.update(n["asset"] for n in scene["render"]["pipeline_graph"]["nodes"] if n.get("asset"))
    files = {path: (ASSETS / path).read_bytes() for path in sorted(assets)}
    manifest = dict(name=scene["name"], entry_scene=entry, scene=entry, format="genesis.editor_scene",
                    required_assets=list(files), version="1.0.0")
    files[entry] = json.dumps(scene).encode()
    files["package.json"] = json.dumps(manifest).encode()
    files["config/package_info.json"] = json.dumps(dict(entities=len(scene["entities"]))).encode()
    errors = genesis_pack.validate_editor_scene(manifest, files)
    if errors:
        raise ValueError(errors)
    genesis_pack.write_package(file, manifest, files.items())


def measure(player, backend, route, fused, folder):
    args = argparse.Namespace(target=folder / "post.scene.json", player=player, assets=ASSETS,
                              width=1280, height=720, warmup=30, samples=90, seed=42)
    frame = reg.measure(args, backend, folder)
    if frame["blank"] or frame["scene_sizes"] != ["1280x720"] or frame["pipeline"] != "visual_graph":
        raise ValueError(f"Unexpected rendering path or capture at {folder}")
    rows = json.loads((folder / (backend + ".frames.json")).read_text())["frames"]
    expected = route if fused else "disabled"
    if any(r.get("post_output") != expected for r in rows):
        raise ValueError(f"Expected {expected} on every frame. Rebuild GenesisPlayer and check {folder}")
    return frame


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("build/post-comparison"))
    parser.add_argument("--player", type=Path, default=reg.REPO_ROOT / "build/bin/genesis_player")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--backend", choices=reg.BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    group.add_argument("--all-backends", action="store_true")
    group.add_argument("--emit-mobile", action="store_true", help="Only export the four Editor scene packages")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out.resolve()))
    report = {}
    for route in ("composite", "fxaa"):
        folders = [run / (route + "-" + mode) for mode in ("separate", "fused")]
        for fused, folder in enumerate(folders):
            folder.mkdir()
            scene = fixture(route, bool(fused))
            reg.write_json(folder / "post.scene.json", scene)
            if args.emit_mobile:
                package(scene, folder.with_suffix(".gpkg"))
        if args.emit_mobile:
            continue
        for backend in reg.BACKENDS if args.all_backends else [args.backend]:
            a, b = [measure(args.player.resolve(), backend, route, bool(i), f) for i, f in enumerate(folders)]
            diff = reg.visual(*(f / (backend + ".png") for f in folders), folders[1] / (backend + ".diff.png"), reg.DEFAULTS)
            before, after = a["post"], b["post"]
            saved = before["write_bytes"] - after["write_bytes"]
            valid = (not diff["failures"] and diff["mae"] <= .1 and diff["worst"] <= 8
                     and a["metrics"]["triangles"] == b["metrics"]["triangles"]
                     and before["draws"] == after["draws"] + 1 and saved == 1280 * 720 * 8
                     and after["targets"] == (3 if route == "composite" else 2))
            report[f"{route}-{backend}"] = dict(separate=a, fused=b, difference=diff, ok=valid)
            print(route, backend, "PASS" if valid else "FAIL", "saved write bytes", saved, "MAE", round(diff["mae"], 5))
    if report:
        reg.write_json(run / "report.json", report)
    print(run)
    return int(any(not row["ok"] for row in report.values()))


if __name__ == "__main__":
    sys.exit(main())
