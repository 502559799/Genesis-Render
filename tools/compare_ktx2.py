#!/usr/bin/env python3
"""Measure uncompressed and Basis material maps with the same scene, camera and draws."""
import argparse
import copy
import json
from pathlib import Path
import sys
import tempfile

if __package__:
    from . import genesis_pack, genesis_regression as regression
else:
    import genesis_pack
    import genesis_regression as regression


def single_codec(scene, codec):
    variant = copy.deepcopy(scene)
    materials = variant["materials"]
    maps = [m for m in materials if m["name"].startswith(codec + " ")]
    kinds = {m["name"].split()[-1] for m in maps}
    if len(maps) != 2 or len(kinds) != 2:
        raise ValueError(f"Expected two different Texture Lab maps for {codec}")
    for entity in variant["entities"]:
        kind = entity.get("material", "").split(" ")[-1]
        if kind in kinds:
            entity["material"] = codec + " " + kind
    variant["materials"] = [m for m in materials if "textures" not in m] + maps
    return variant, maps


def mobile_package(assets, out, scene, codec, mode):
    variant, maps = single_codec(scene, codec)
    files = {}
    pending = []
    # Cache keys must differ, but geometry, camera and visible maps stay fixed.
    for i in range(12 if mode else 1):
        for mat in maps:
            path = mat["textures"]["base_color"]
            if not i:
                files[path] = (assets / path).read_bytes()
                continue
            key = f"textures/copy{i}/{Path(path).name}"
            files[key] = files[path]
            if mode == "Batch":
                clone = copy.deepcopy(mat)
                clone["name"] += str(i)
                clone["textures"]["base_color"] = key
                variant["materials"].append(clone)
            else:
                pending.append(key)
    if pending:
        script = "scripts/probe.lua"
        variant["entities"].append({"name": "Probe", "components": {"script": {
            "path": script, "language": "lua", "enabled": True}}})
        paths = ", ".join(map(json.dumps, pending))
        step = len(pending) if mode == "Burst" else 1
        files[script] = f"""local paths = {{{paths}}}

local frame = 0
local next_path = 1
function tick(dt,id)
  frame = frame + 1
  if frame < 150 or next_path > #paths then return end
  for i=1,{step} do
    assert(genesis.preload_texture(paths[next_path]),paths[next_path])
    next_path = next_path + 1
  end
end
""".encode()
    entry = "scenes/probe.scene.json"
    manifest = dict(name="TextureProbe", entry_scene=entry, scene=entry, format="genesis.editor_scene",
                    required_assets=list(files), version="1.0.0")
    files[entry] = json.dumps(variant).encode()
    files["package.json"] = json.dumps(manifest).encode()
    files["config/package_info.json"] = json.dumps(dict(entities=len(variant["entities"]))).encode()
    errors = genesis_pack.validate_editor_scene(manifest, files)
    if errors:
        raise ValueError(errors)
    genesis_pack.write_package(out / f"{codec}{mode}.gpkg", manifest, files.items())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=regression.BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    parser.add_argument("--out", type=Path, default=Path("build/ktx2-comparison"))
    parser.add_argument("--player", type=Path, default=regression.REPO_ROOT / "build/bin/genesis_player")
    parser.add_argument("--emit-mobile", action="store_true",
                        help="Write startup and runtime preload .gpkg probes instead of running desktop captures")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="run-", dir=args.out.resolve()))
    assets = regression.REPO_ROOT / "assets"
    scene = json.loads((assets / "scenes/texture_lab.scene.json").read_text())
    report = {}
    for codec in ("PNG", "ETC1S", "UASTC"):
        if args.emit_mobile:
            for mode in ("", "Batch", "Burst", "Spread"):
                mobile_package(assets, run, scene, codec, mode)
            continue
        variant, maps = single_codec(scene, codec)
        folder = run / codec
        folder.mkdir()
        target = folder / "compare.scene.json"
        regression.write_json(target, variant)
        config = argparse.Namespace(target=target, assets=assets, player=args.player.resolve(),
                                    width=960, height=540, seed=42, warmup=30, samples=90)
        frame = regression.measure(config, args.backend, folder)
        if frame["blank"] or frame["dynamic_resolution"]:
            raise RuntimeError(f"Invalid capture at {folder}")
        metrics = frame["metrics"]
        if codec == "PNG":
            reference = metrics
        if metrics["draws"] != reference["draws"] or metrics["triangles"] != reference["triangles"]:
            raise RuntimeError("Geometry changed between runs")
        image = args.backend + ".png"
        diff = regression.visual(run / "PNG" / image, folder / image, folder / "diff.png", regression.DEFAULTS)
        # Lossy codecs have different quality tradeoffs. Report differences
        # without imposing the identical-renderer regression thresholds.
        diff.pop("failures")
        saved = round((reference["gpu_texture_mib"] - metrics["gpu_texture_mib"]) * 2**20)
        report[codec] = dict(source_bytes=sum((assets / m["textures"]["base_color"]).stat().st_size for m in maps),
                             saved_texture_bytes=saved, frame=frame, difference=diff)
        print(codec, "saved bytes", saved, "MAE", round(diff["mae"], 4), "SSIM", round(diff["ssim"], 6))
    if args.emit_mobile:
        print(run)
        return
    regression.write_json(run / "report.json", report)
    print(run / "report.json")


if __name__ == "__main__":
    main()
