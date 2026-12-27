#!/usr/bin/env python3
"""Compare graphics pipeline creation in independent, fixed-step Player sessions."""
import argparse
import json
from pathlib import Path
import sys
import tempfile

if __package__:
    from . import compare_post, genesis_regression as reg
else:
    import compare_post
    import genesis_regression as reg


def measure(player, backend, folder):
    args = argparse.Namespace(target=folder / "warmup.scene.json", player=player, assets=compare_post.ASSETS,
                              width=1280, height=720, warmup=0, samples=10, seed=42)
    capture = reg.measure(args, backend, folder)
    profile = json.loads((folder / (backend + ".frames.json")).read_text())
    pipelines = profile["pipelines"]
    if capture["blank"] or not pipelines["first"] or capture["scene_sizes"] != ["1280x720"]:
        raise ValueError(f"Missing first frame or invalid capture at {folder}")
    return dict(pipelines=pipelines, draws=capture["metrics"]["draws"], outputs=capture["post"]["outputs"],
                triangles=capture["metrics"]["triangles"], path=capture["pipeline"],
                later_created=sum(r["pipeline_created"] for r in profile["frames"]),
                later_failed=sum(r["pipeline_failed"] for r in profile["frames"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("build/shader-comparison"))
    parser.add_argument("--player", type=Path, default=reg.REPO_ROOT / "build/bin/genesis_player")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--backend", choices=reg.BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    group.add_argument("--all-backends", action="store_true")
    group.add_argument("--emit-mobile", action="store_true", help="Export paired scene packages only")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out.resolve()))
    report = {}
    for route in ("composite", "fxaa"):
        folders = [run / (route + "-" + mode) for mode in ("lazy", "warm")]
        for enabled, folder in enumerate(folders):
            folder.mkdir()
            scene = compare_post.fixture(route, True)
            scene["name"] = "M2-3 " + route
            if enabled:
                scene["render"]["prewarm_pipelines"] = True
            reg.write_json(folder / "warmup.scene.json", scene)
            if args.emit_mobile:
                compare_post.package(scene, folder.with_suffix(".gpkg"))
        if args.emit_mobile:
            continue
        for backend in reg.BACKENDS if args.all_backends else [args.backend]:
            a, b = [measure(args.player.resolve(), backend, f) for f in folders]
            diff = reg.visual(*(f / (backend + ".png") for f in folders), folders[1] / (backend + ".diff.png"), reg.DEFAULTS)
            lazy, warm = a["pipelines"], b["pipelines"]
            valid = (not lazy["requested"] and warm["requested"] and not warm["limited"]
                     and 0 < warm["warmup"]["created"] <= 32 and not warm["warmup"]["failed"]
                     and lazy["first"]["created"] == warm["warmup"]["created"] and not warm["first"]["created"]
                     and all(not c["pipelines"]["first"]["failed"] and not c["later_failed"]
                             and not c["later_created"] and c["path"] == "visual_graph" and c["outputs"] == [route]
                             for c in (a, b))
                     and a["triangles"] == b["triangles"] and a["draws"] == b["draws"]
                     and not diff["failures"] and diff["worst"] == 0)
            report[f"{route}-{backend}"] = dict(lazy=a, warm=b, difference=diff, ok=valid)
            print(route, backend, "PASS" if valid else "FAIL", "first frame", lazy["first"]["created"],
                  "->", warm["first"]["created"], "prewarmed", warm["warmup"]["created"],
                  "in", round(warm["elapsed_ms"], 3), "ms", "max pixel delta", diff["worst"], flush=True)
    if report:
        reg.write_json(run / "report.json", report)
    print(run)
    return int(any(not row["ok"] for row in report.values()))


if __name__ == "__main__":
    sys.exit(main())
