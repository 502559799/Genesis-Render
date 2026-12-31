#!/usr/bin/env python3
"""GS-2 desktop acceptance. Export a scene and compare clean Player processes after moving the sources."""

import argparse
import gzip
import json
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

from test_stage2_cli_and_ipc import decode_png_rgba


REPO = Path(__file__).resolve().parents[1]


def mixed_scene(project, doc):
    """A red ECS SPLAT on the left, a blue SPZ graph source on the right."""
    (project / "splats/left.splat").write_bytes(
        struct.pack("<6f8B", -1, 1.8, 0, .32, .45, .1, 255, 0, 0, 255, 255, 128, 128, 128))
    raw = struct.pack("<4sIII3e10B", b"NGSP", 1, 1, 0, 1, 1.8, 0,
                      255, 0, 0, 255, 142, 147, 120, 128, 128, 128)
    (project / "splats/right.spz").write_bytes(gzip.compress(raw, mtime=0))
    doc["entities"][1].update(name="Left", components={"gaussian_splat": {"path": "splats/left.splat"}})
    doc["render"].update(pipeline="graph", pipeline_graph={
        "version": 1,
        "nodes": [{"id": 1, "type": "scene_pass"},
                  {"id": 2, "type": "gaussian_splats", "asset": "splats/right.spz"},
                  {"id": 3, "type": "viewport_output"}],
        "links": [{"id": i, "from_node": i, "from_slot": 0, "to_node": i+1, "to_slot": 0}
                  for i in (1, 2)]})


def verify(out, binaries, backends, mixed):
    label = "MixedSources" if mixed else "GaussianStudio"
    with tempfile.TemporaryDirectory(prefix="genesis-gs2-") as temp:
        project = Path(temp) / "project"
        (project / "splats").mkdir(parents=True)
        (project / "scenes").mkdir()
        scene = project / "scenes" / "studio.scene.json"
        sample = REPO / "assets/scenes/gaussian_studio.scene.json"
        if mixed:
            doc = json.loads(sample.read_text())
            doc["name"] = label
            mixed_scene(project, doc)
            scene.write_text(json.dumps(doc))
        else:
            shutil.copyfile(sample, scene)
            shutil.copy(REPO / "assets/splats/genesis_gaussians.ply", project / "splats")

        def run(name, app, backend, assets, *args):
            command = [binaries / app, "--backend", backend, "--assets", assets,
                       "--headless", "--frames", "4", *args]
            with (out / f"{label}-{name}.log").open("w") as log:
                subprocess.run(command, cwd=temp, check=True, stdout=log, stderr=subprocess.STDOUT, timeout=90)

        package = out / f"{label}.gpkg"
        run("editor", "genesis_editor", backends[0], project, "--scene", scene,
            "--screenshot", out / f"{label}-editor.png", "--export-package", package)

        def capture(backend, packed):
            tag = backend + ("-package" if packed else "-scene")
            image = out / f"{label}-{tag}.png"
            assets = Path(temp) / backend if packed else project
            if packed:
                assets.mkdir()
            source = ["--package", package] if packed else ["--scene", scene]
            run(tag, "genesis_player", backend, assets, *source, "--width", "960", "--height", "640",
                "--screenshot", image)
            return image.read_bytes()

        originals = {backend: capture(backend, False) for backend in backends}
        project.rename(Path(temp) / "unmounted")
        for backend in backends:
            if capture(backend, True) != originals[backend]:
                raise AssertionError(f"{label} / {backend} packaged image differs from source")
            print(f"{label} / {backend} matched source PNG with original project unmounted", flush=True)

        w, h, rgba = decode_png_rgba(out / f"{label}-{backends[0]}-package.png")
        if mixed:
            def pixel(x):
                start = 4 * (w * (h // 2) + x)
                return rgba[start:start+3]
            left, right = pixel(w // 2 - 129), pixel(w // 2 + 129)
            if not (left[0] > 150 and left[2] < 20 and right[2] > 150 and right[0] < 20):
                raise AssertionError(f"expected red and blue clouds, got {list(left)}, {list(right)}")
        elif sum(v > 100 for v in rgba[1::4]) < 5000:
            raise AssertionError("expected a visible double helix")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=REPO / "build/bin")
    parser.add_argument("--out", type=Path, default=REPO / "build/gs2-acceptance")
    parser.add_argument("--backends", nargs="+", default=["metal", "vulkan", "gl", "webgpu"])
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for mixed in (False, True):
        verify(args.out.resolve(), args.bin.resolve(), args.backends, mixed)
