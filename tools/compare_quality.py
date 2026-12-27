#!/usr/bin/env python3
"""Measure effect tiers on a fixed Camera Lab scene, keeping output and scene size identical."""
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


def fixture(tier):
    scene = compare_post.fixture("fxaa", True)
    scene["name"] = "M2-4 / Effect quality"
    render = scene["render"]
    render.update(shadows=True, shadow_map_size=2048, shadow_cascades=4, shadow_max_distance=20,
                  volume_fog=True, fog_density=.009, volume_steps=32, cloud_speed=0,
                  ddgi=True, ddgi_strength=.18, probe_budget=24, prewarm_pipelines=True)
    if tier != "inherit":
        render["quality_tier"] = tier
    graph = render["pipeline_graph"]
    graph["nodes"].insert(0, dict(id=8, type="shadow_map", mode=4, pos=[-225, 30]))
    graph["links"].insert(0, dict(from_node=8, to_node=1))
    next(n for n in graph["nodes"] if n["type"] == "screen_reflection")["mode"] = 2
    return scene


# The fixture stays within High. Inherit without a Player override is the reference.
BUDGETS = {"scene": (2048, 4, 96, 32, 24), "high": (2048, 4, 96, 32, 24),
           "medium": (1024, 2, 64, 16, 12), "low": (512, 1, 32, 8, 4)}


def measure(player, backend, folder, tier):
    # Allow even the lowest tier to finish all 108 probes before measuring.
    args = argparse.Namespace(target=folder / "quality.scene.json", player=player, assets=compare_post.ASSETS,
                              width=1280, height=720, warmup=32, samples=60, seed=42)
    capture = reg.measure(args, backend, folder)
    profile = json.loads((folder / (backend + ".frames.json")).read_text())
    q = profile["quality"]
    effective = q["effective"]
    budgets = tuple(q[k] for k in ("shadow_atlas", "cascades", "reflection_steps", "volume_steps", "probe_budget"))
    expected = "scene" if tier == "inherit" else tier
    valid = (q["scene"] == tier and q["requested"] == expected and
             (effective in ("low", "medium", "high") if tier == "auto" else effective == expected) and
             budgets == BUDGETS[effective] and q["probes_updated"] == 0 and not capture["blank"] and
             capture["scene_sizes"] == ["1280x720"] and capture["post"]["outputs"] == ["fxaa"] and
             profile["pipelines"]["requested"] and not profile["pipelines"]["warmup"]["failed"] and
             not profile["pipelines"]["first"]["failed"] and not profile["pipelines"]["first"]["created"] and
             not any(f["pipeline_failed"] or f["pipeline_created"] for f in profile["frames"]))
    if tier != "inherit":
        file = backend + ".png"
        diff = reg.visual(folder.parent / "inherit" / file, folder / file, folder / (backend + ".diff.png"), reg.DEFAULTS)
        # Lower tiers intentionally trade sample count for cost. Preserve the
        # measurements, without treating every visible change as a regression.
        capture["difference"] = {k: v for k, v in diff.items() if k != "failures"}
        if effective in ("scene", "high"):
            valid &= diff["worst"] == 0
        else:
            valid &= diff["worst"] > 0
        if tier == "auto" and effective in ("low", "medium", "high"):
            # Compare against the equivalent manual tier, even on a device
            # that chose a lower budget than the authored reference.
            matched = reg.visual(folder.parent / effective / file, folder / file,
                                 folder / (backend + ".manual.diff.png"), reg.DEFAULTS)
            capture["manual_max_delta"] = matched["worst"]
            valid &= matched["worst"] == 0
    return dict(**capture, quality=q, ok=valid)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=Path("build/quality-comparison"))
    parser.add_argument("--player", type=Path, default=reg.REPO_ROOT / "build/bin/genesis_player")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--backend", choices=reg.BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    group.add_argument("--all-backends", action="store_true")
    group.add_argument("--emit-mobile", action="store_true", help="Only write scenes and .gpkg files")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out.resolve()))
    report = {}
    for tier in ("inherit", "scene", "low", "medium", "high", "auto"):
        folder = run / tier
        folder.mkdir()
        scene = fixture(tier)
        reg.write_json(folder / "quality.scene.json", scene)
        if args.emit_mobile:
            compare_post.package(scene, folder.with_suffix(".gpkg"))
            continue
        for backend in reg.BACKENDS if args.all_backends else [args.backend]:
            item = measure(args.player.resolve(), backend, folder, tier)
            report[f"{backend}-{tier}"] = item
            print(backend, tier, item["quality"]["effective"], "PASS" if item["ok"] else "FAIL",
                  "GPU median ms", item["metrics"]["gpu_p50_ms"], "draws", item["metrics"]["draws"],
                  "SSIM", round(item.get("difference", {}).get("ssim", 1), 5), flush=True)
    if report:
        reg.write_json(run / "report.json", report)
    print(run)
    return int(any(not row["ok"] for row in report.values()))


if __name__ == "__main__":
    sys.exit(main())
