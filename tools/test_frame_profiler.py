#!/usr/bin/env python3
"""Exercise the desktop profiler in isolation, including real GPU submissions."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BACKENDS = {"metal": "Metal", "vulkan": "Vulkan", "gl": "OpenGL", "webgpu": "WebGPU"}


def check(backend, workspace, out):
    stem = out / f"{backend}-{workspace}"
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        report = Path(tmp) / "frames.json"
        command = [str(ROOT / "build/bin/genesis_editor"), "--backend", backend,
                   "--headless", "--frames", "18", "--workspace", workspace,
                   "--slow-ms", "0.1", "--profile-report", str(report),
                   "--screenshot", str(stem.with_suffix(".png"))]
        if workspace != "3d":
            command.extend(["--scene", "assets/scenes/rhi_diagnostics.scene.json"])
        with stem.with_suffix(".log").open("w") as log:
            subprocess.run(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
        data = json.loads(report.read_text())
        report.replace(stem.with_suffix(".json"))
    assert data["backend"] == BACKENDS[backend] and data["capabilities"]
    frames = data["frames"]
    assert len(frames) == 18 and len({f["frame"] for f in frames}) == 18
    assert data["worst"]["wall_ms"] == max(f["wall_ms"] for f in frames)
    assert data["slow_frames"] == [f for f in frames if f["slow"]]
    assert all(f["slow"] == (f["wall_ms"] >= f["threshold_ms"]) for f in frames)
    ready = 0
    for f in frames:
        assert f["workspace"].lower() == workspace and f["wall_ms"] > 0
        assert f["stages"]["Render CPU"]["calls"] == 1 and f["longest_wait_site"]
        assert f["details"]["Readback"]["calls"] == 0
        assert f["passes"] and not f["dropped_passes"]
        if workspace != "pipeline":
            assert f["details"]["Preview copy"]["calls"] == f["preview_pixels"] == 0
            assert not any(p["preview"] for p in f["passes"])
        if f["gpu_state"] == "ready":
            ready += 1
            assert f["gpu_ms"] >= 0
            for p in f["passes"]:
                if p["gpu_ms"] is not None:
                    assert 0 <= p["gpu_ms"] <= f["gpu_ms"] * 1.1 + 0.05, (backend, f["frame"], f["gpu_ms"], p)
        else:
            assert f["gpu_ms"] is None and f["gpu_source"]
    last = frames[-1]
    assert last["upload_bytes"] and last["draw_calls"]
    if workspace == "3d":
        assert last["effective"] == "editor_only" and last["skipped_main"]
        assert any(p["name"] == "editor.viewport3d" for p in last["passes"])
        assert data["last_3d_slow"]["workspace"] == "3D"
    else:
        assert {r["node"] for r in last["routes"]} == {1, 2}
        assert {1, 2}.issubset({p["node"] for p in last["passes"]})
        if workspace == "pipeline":
            copies = last["details"]["Preview copy"]["calls"]
            assert copies == sum(p["preview"] for p in last["passes"]) > 0 and last["preview_pixels"]
    # On the desktop review machine all four drivers expose GPU timing.
    if not ready and any(f["gpu_state"] != "unavailable" for f in frames):
        raise AssertionError(f"No usable GPU results for {stem}")
    if backend == "metal":
        assert ready
    print(f"{stem.name}: {ready}/{len(frames)} GPU frames, {last['gpu_source']}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backends", nargs="+", choices=BACKENDS, default=list(BACKENDS))
    args = parser.parse_args()
    args.out.mkdir(exist_ok=True, parents=True)
    for selected in args.backends:
        for view in ("3d", "profiler", "pipeline"):
            check(selected, view, args.out.resolve())
