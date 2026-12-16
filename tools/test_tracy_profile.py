#!/usr/bin/env python3
"""Compare actual Tracy 0.14.1 captures with the shared Editor frame data."""
import argparse
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]


def capture(args, backend, editor_history):
    name = backend if editor_history else f"{backend}-tracy-only"
    base = args.out / name
    report = base.with_suffix(".json")
    trace = base.with_suffix(".tracy")
    command = [str(args.editor), "--backend", backend, "--headless", "--workspace", "profiler",
               "--scene", "assets/scenes/rhi_diagnostics.scene.json", "--frames", str(args.frames)]
    command += ["--profile-report", str(report)] if editor_history else ["--no-profile"]
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = str(sock.getsockname()[1])
    log_path = base.with_suffix(".log")
    with log_path.open("w") as log, base.with_suffix(".capture.log").open("w") as output:
        app = subprocess.Popen(command, env=dict(os.environ, TRACY_PORT=port), cwd=ROOT,
                               stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 45
            while "[Engine] ready" not in log_path.read_text(errors="replace"):
                assert app.poll() is None and time.monotonic() < deadline, log_path
                time.sleep(0.02)
            subprocess.run([str(args.tools / "tracy-capture"), "-p", port, "-a", "127.0.0.1",
                            "-o", str(trace), "-f"], check=True, stdout=output, stderr=subprocess.STDOUT,
                           timeout=100)
            assert app.wait(timeout=15) == 0, log_path
        finally:
            if app.poll() is None:
                app.kill()
                app.wait()

    export = str(args.tools / "tracy-csvexport")
    zones = subprocess.check_output([export, str(trace)], text=True)
    for zone, file in (("Render/renderFrame", "engine.cpp"), ("Editor/tasks", "editor_app.cpp")):
        assert any(line.startswith(zone + ",") and file in line for line in zones.splitlines()), zone
    messages = subprocess.check_output([export, "-m", str(trace)], text=True)
    rows = {}
    for line in messages.splitlines():
        if not line.startswith("Genesis "):
            continue
        text = line.rsplit(",", 1)[0]
        match = re.match(r"Genesis (Frame|GPU|Pass) frame=(\d+)(?: pass=(\d+))? ", text)
        if not match:
            continue
        kind, frame, pid = match.groups()
        key = (kind, int(frame), int(pid) if pid else None)
        assert key not in rows, ("duplicate", key)
        rows[key] = text
    indices = {f for kind, f, _ in rows if kind == "Frame"}
    assert len(indices) >= 10, (name, "increase --frames for slower connections")
    assert indices == {f for kind, f, _ in rows if kind == "GPU"}
    assert all(("Pass", i, 0) in rows for i in indices)
    checked = 0
    if editor_history:
        for f in json.loads(report.read_text())["frames"]:
            if not f["tracy_connected"]:
                continue
            i = f["frame"]
            header = rows["Frame", i, None]
            assert f"wall_ms={f['wall_ms']:.6f} workspace={f['workspace']} passes={len(f['passes'])}" in header, header
            gpu = rows["GPU", i, None]
            if f["gpu_ms"] is not None:
                assert f"gpu_ms={f['gpu_ms']:.6f}" in gpu, gpu
            for p in f["passes"]:
                line = rows["Pass", i, p["pass_id"]]
                ms = "n/a" if p["gpu_ms"] is None else f"{p['gpu_ms']:.6f}"
                assert line.endswith(f"node={p['node']} cpu_ms={p['cpu_ms']:.6f} gpu_ms={ms} name={p['name']}"), line
                checked += 1
        assert checked, name
    print(f"{name}: {len(indices)} captured frames, {checked} pass comparisons", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--editor", type=Path, required=True, help="Editor built with GENESIS_ENABLE_TRACY=ON")
    parser.add_argument("--tools", type=Path, required=True, help="Directory containing tracy-capture and tracy-csvexport")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backends", nargs="+", choices=("metal", "vulkan", "gl", "webgpu"), default=["metal"])
    parser.add_argument("--frames", type=int, default=800)
    options = parser.parse_args()
    options.out = options.out.resolve()
    options.editor = options.editor.resolve()
    options.out.mkdir(exist_ok=True, parents=True)
    for selected in options.backends:
        capture(options, selected, True)
    capture(options, options.backends[0], False)
