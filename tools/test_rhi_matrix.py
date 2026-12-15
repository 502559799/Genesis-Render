#!/usr/bin/env python3
"""Probe real desktop backends independently, keep logs and compare actual graph routes."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BACKENDS = {"metal": "Metal", "gl": "OpenGL", "vulkan": "Vulkan", "webgpu": "WebGPU"}


def probe(backend, output):
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        report = Path(tmp) / "device.json"
        argv = [str(ROOT / "build/bin/genesis_editor"), "--backend", backend, "--headless",
                "--scene", "assets/scenes/rhi_diagnostics.scene.json", "--workspace", "rhi",
                "--frames", "12", "--rhi-report", str(report), "--screenshot", str(output / f"{backend}.png")]
        with (output / f"{backend}.log").open("w") as log:
            subprocess.run(argv, cwd=ROOT, check=True, timeout=90, stdout=log, stderr=subprocess.STDOUT)
        data = json.loads(report.read_text())
        report.replace(output / f"{backend}.json")
    assert data["backend"] == BACKENDS[backend] and data["runtime"] == "desktop"
    assert not data["device_lost"]
    frame = data["frame"]
    assert frame["index"] and frame["preview_count"] == 0, frame
    assert frame["requested"] == frame["effective"] == "visual_graph", frame
    assert not frame["source_error"] and not frame["fallback"], frame
    features = {row["id"]: row for row in data["features"]}
    assert len(features) == len(data["features"])
    assert len(frame["routes"]) == 2, frame
    assert {row["node"] for row in frame["routes"]} == {1, 2}, frame
    assert {row["id"] for row in frame["routes"]} == {"hybrid_trace", "ray_trace"}
    for row in data["features"] + frame["routes"]:
        assert row["status"] in ("full", "degraded", "unavailable")
        assert row["status"] == "full" or row["reason"], row
    for row in frame["routes"]:
        expected = features[row["id"]]
        assert row["status"] == expected["status"] != "unavailable" and row["path"] == expected["path"], (expected, row)
        if row["id"] == "ray_trace":
            assert row["path"] == ("compute" if data["device_flags"]["compute"] else "cpu_upload")
        if row["path"] == "inline_query":
            assert data["primary_rt"]["hardware"] and data["primary_rt"]["inline_ray_query"]
        if row["path"] == "fragment_bvh":
            assert backend == "gl" and not data["device_flags"]["compute"]
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backends", nargs="+", choices=list(BACKENDS), default=list(BACKENDS))
    args = parser.parse_args()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=True)
    reports, failures = [], []
    for backend in args.backends:
        try:
            doc = probe(backend, output)
            reports.append(doc)
            print(backend, doc["device"], [r["path"] for r in doc["frame"]["routes"]], flush=True)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, AssertionError) as exc:
            failures.append(backend)
            print(f"FAIL {backend}: {exc}. See {output / (backend + '.log')}", flush=True)

    rows = {}
    for doc in reports:
        for group, prefix in ((doc["frame"]["routes"], "Executed / "), (doc["features"], "Device / ")):
            for r in group:
                rows.setdefault(prefix + r["label"], {})[doc["backend"]] = f'{r["status"]} ({r["path"]})'
    headers = [BACKENDS[b] for b in args.backends]
    lines = ["# Desktop RHI", "", "| Feature | " + " | ".join(headers) + " |",
             "|---" * (1 + len(headers)) + "|"]
    for label, results in rows.items():
        lines.append(f"| {label} | " + " | ".join(results.get(b, "probe failed") for b in headers) + " |")
    for doc in reports:
        lines += ["", f'## {doc["backend"]} · {doc["device"]}', "", doc["api"], ""]
        lines += [f'- **{r["label"]}** · {r["reason"]}' for r in doc["features"] if r["reason"]]
    (output / "matrix.md").write_text("\n".join(lines) + "\n")
    if failures:
        raise SystemExit(f"Failed probes: {failures}")


if __name__ == "__main__":
    main()
