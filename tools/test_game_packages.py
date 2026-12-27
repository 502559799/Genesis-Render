#!/usr/bin/env python3
"""Offline validation for built-in games and the Editor's scene package profile."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKER = ROOT / "tools" / "genesis_pack.py"


def run(*args, expected=0):
    result = subprocess.run([sys.executable, str(PACKER), *map(str, args)],
                            text=True, capture_output=True)
    if result.returncode != expected:
        raise AssertionError(f"{args}: exit {result.returncode} != {expected}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def main():
    with tempfile.TemporaryDirectory(prefix="genesis_editor_scene_") as temp:
        root = Path(temp)
        scene = "scenes/lab.scene.json"
        material = "materials/lab.materials.json"
        asset = "textures/lab.hdr"
        meta = {"format": "genesis.editor_scene", "scene": scene, "entry_scene": scene,
                "required_assets": [asset]}
        files = {"package.json": meta, scene: {"entities": [], "material_files": [material]},
                 material: {"materials": []}, "config/package_info.json": {"entities": 0}}
        for name, data in files.items():
            (root / name).parent.mkdir(parents=True, exist_ok=True)
            (root / name).write_text(json.dumps(data))
        run("validate", root, expected=2)  # required asset missing
        (root / asset).parent.mkdir()
        (root / asset).write_bytes(b"test")
        run("build", root, "-o", root / "lab.gpkg")
        run("validate", root / "lab.gpkg")
        (root / material).unlink()
        run("validate", root, expected=2)
        (root / material).write_text(json.dumps(files[material]))
        del meta["format"]
        (root / "package.json").write_text(json.dumps(meta))
        run("validate", root, expected=2)  # unchanged full-package requirements

    for game in ("flappy_bird", "gomoku"):
        package = ROOT / "assets" / "packages" / f"{game}.gpkg"
        run("validate", package)
        listing = run("list", package)
        assert game in listing
        with tempfile.TemporaryDirectory(prefix=f"genesis_{game}_") as temp:
            run("extract", package, temp)
            entry = json.loads((Path(temp) / "config" / "game.json").read_text(encoding="utf-8"))
            assert entry["format"] == "genesis.builtin_game"
            assert entry["game"] == game
            assert isinstance(entry["config"], dict) and entry["config"]

    with tempfile.TemporaryDirectory(prefix="genesis_bad_game_") as temp:
        bad = Path(temp)
        source = ROOT / "assets" / "packages" / "flappy_bird_src"
        for relative in ("package.json", "config/game.json"):
            target = bad / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes((source / relative).read_bytes())
        entry_path = bad / "config" / "game.json"
        entry = json.loads(entry_path.read_text(encoding="utf-8"))
        entry["config"]["unknown_option"] = 123
        entry_path.write_text(json.dumps(entry), encoding="utf-8")
        run("validate", bad, expected=2)
        run("build", bad, "-o", bad / "invalid.gpkg", expected=2)
    print("game package validation: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
