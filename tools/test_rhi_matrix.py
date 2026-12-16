#!/usr/bin/env python3
"""Probe real desktop backends independently, keep logs and compare actual graph routes."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BACKENDS = {"metal": "Metal", "gl": "OpenGL", "vulkan": "Vulkan", "webgpu": "WebGPU"}


def verify_query_only(data, profile, output, env):
    vk = data["vulkan_rt"]
    features = {row["id"]: row for row in data["features"]}
    if not vk["query_only_requested"] or vk["enabled"]["trace_rays"] or vk["enabled"]["ray_queue"]:
        raise ValueError(f"TraceRays isolation failed: {vk}")
    if not vk["enabled"]["inline_query"] or not data["primary_rt"]["inline_ray_query"]:
        query = features["inline_query"]
        raise ValueError(f"Native Vulkan query required on {data['device']}: {query['cause']}, "
                         f"{query['probe']['evidence']}, {vk['dependencies']['evidence']}. "
                         f"Actual path: {features['hybrid_trace']['path']}")
    for key in ("trace_rays", "ray_queue"):
        row = features[key]
        if row["probe"]["state"] == "exposed" and row["cause"] != "not_enabled":
            raise ValueError(f"Unexpected diagnostic for deliberately disabled {key}: {row}")
    frames = profile["frames"]
    if len(frames) != 12 or any(not any(r["feature"] == "hybrid_trace" and r["path"] == "inline_query"
                                        and r["status"] == "full" for r in f["routes"]) for f in frames):
        raise ValueError("Expected a native inline query on every captured frame")

    # Verify pixels, AS compaction and refit on the same restricted Vulkan device configuration.
    log_path = output / "vulkan-hybrid.log"
    with log_path.open("w") as log:
        result = subprocess.run([str(ROOT / "build/bin/genesis_tests"), "--backend", "vulkan",
                                 "--filter", "hybrid_rhi"], cwd=ROOT, env=env, stdout=log,
                                stderr=subprocess.STDOUT, timeout=180)
    summary = log_path.read_text(errors="replace")
    if (result.returncode or "native_inline_query_build_compact_and_refit" not in summary
            or "gbuffer_zero_copy_effects_and_resize" not in summary
            or not re.search(r"tests skipped\s*:\s*0\b", summary) or "RESULT: PASS" not in summary):
        raise ValueError(f"Native Vulkan GPU checks failed or skipped. See {log_path}")


def probe(backend, output, query_only=False):
    env = os.environ.copy()
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        report = Path(tmp) / "device.json"
        argv = [str(ROOT / "build/bin/genesis_editor"), "--backend", backend, "--headless",
                "--scene", "assets/scenes/rhi_diagnostics.scene.json", "--workspace", "rhi",
                "--frames", "12", "--rhi-report", str(report), "--screenshot", str(output / f"{backend}.png")]
        if backend == "vulkan":
            profile = Path(tmp) / "profile.json"
            argv.extend(["--profile-report", str(profile)])
        if query_only:
            env["GENESIS_VK_QUERY_ONLY"] = "1"
            argv.append("--validation")
        with (output / f"{backend}.log").open("w") as log:
            subprocess.run(argv, cwd=ROOT, env=env, check=True, timeout=90, stdout=log, stderr=subprocess.STDOUT)
        data = json.loads(report.read_text())
        report.replace(output / f"{backend}.json")
        if backend == "vulkan":
            profile = profile.replace(output / "vulkan-profile.json")
    assert data["backend"] == BACKENDS[backend] and data["runtime"] == "desktop"
    assert data["schema_version"] == 2
    assert ("vulkan_runtime" in data) == (backend == "vulkan")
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
        assert (row["cause"] == "none") == (row["status"] == "full"), row
        assert (row["implementation"] == "none") == (row["status"] == "unavailable"), row
        assert row["probe"]["state"] == "unknown" or row["probe"]["evidence"], row
        if row["cause"] == "hardware_unsupported":
            assert row["probe"]["state"] == "hardware_unsupported", row
        if row["translation_limited"]:
            assert row["cause"] == "driver_limited" and data["vulkan_runtime"]["moltenvk"], row
    for key in ("mesh_shader", "task_shader", "vrs", "virtual_textures"):
        row = features[key]
        if row["probe"]["state"] == "exposed" and row["status"] == "unavailable":
            assert row["cause"] == "engine_missing", row
    if backend == "vulkan":
        runtime = data["vulkan_runtime"]
        capture = json.loads(profile.read_text())
        assert capture["vulkan_runtime"] == runtime and capture["vulkan_rt"] == data["vulkan_rt"]
        assert runtime["device_api"] == data["api"]
        requested, device, effective = (tuple(map(int, runtime[key].split(".")))
                                        for key in ("requested_api", "device_api", "effective_api"))
        assert effective == min(requested, device), runtime
        if runtime["loader_api"]:
            assert requested <= tuple(map(int, runtime["loader_api"].split("."))), runtime
        if runtime["moltenvk"]:
            assert runtime["driver_name"] and runtime["driver_info"], runtime
            for row in data["features"]:
                if row["cause"] == "driver_limited" and row["probe"]["evidence"].startswith("Missing VK_"):
                    assert row["translation_limited"], row
        vk = data["vulkan_rt"]
        enabled = vk["enabled"]
        provider = data["primary_rt"]
        assert not enabled["ray_queue"] or enabled["trace_rays"], vk
        if any(enabled.values()):
            assert vk["dependencies"]["state"] == "exposed", vk
        for key, field in (("inline_query", "inline_ray_query"), ("trace_rays", "trace_rays"),
                           ("ray_queue", "ray_queue")):
            usable = enabled[key] and not vk["init_failed"][key]
            assert (features[key]["status"] == "full") == usable == provider[field], (vk, provider)
            if enabled[key]:
                assert features[key]["probe"]["state"] == "exposed", features[key]
            if vk["init_failed"][key]:
                assert features[key]["cause"] == "runtime_failure", features[key]
        assert (features["hybrid_trace"]["path"] == "inline_query") == provider["inline_ray_query"]
        assert not provider["ray_queue"] or provider["trace_rays"]
        if not provider["trace_rays"] and provider["inline_ray_query"]:
            assert provider["max_recursion_depth"] == 0
    if backend == "metal":
        assert features["trace_rays"]["cause"] == "api_limited"
    if backend == "webgpu":
        assert features["inline_query"]["cause"] == "api_limited"
    for row in frame["routes"]:
        expected = features[row["id"]]
        assert row["translation_limited"] == expected["translation_limited"], row
        assert row["cause"] == expected["cause"] and row["implementation"] == expected["implementation"], row
        assert row["status"] == expected["status"] != "unavailable" and row["path"] == expected["path"], (expected, row)
        if row["id"] == "ray_trace":
            assert row["path"] == ("compute" if data["device_flags"]["compute"] else "cpu_upload")
        if row["path"] == "inline_query":
            assert data["primary_rt"]["hardware"] and data["primary_rt"]["inline_ray_query"]
        if row["path"] == "fragment_bvh":
            assert backend == "gl" and not data["device_flags"]["compute"]
    if query_only:
        verify_query_only(data, capture, output, env)
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--backends", nargs="+", choices=list(BACKENDS))
    parser.add_argument("--require-vulkan-query-only", action="store_true",
                        help="Disable TraceRays and require real Vulkan inline queries, including GPU tests")
    args = parser.parse_args()
    if not args.backends:
        args.backends = ["vulkan"] if args.require_vulkan_query_only else list(BACKENDS)
    if args.require_vulkan_query_only and "vulkan" not in args.backends:
        parser.error("--require-vulkan-query-only requires the Vulkan backend")
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=True)
    reports, failures = [], []
    for backend in args.backends:
        try:
            doc = probe(backend, output, args.require_vulkan_query_only and backend == "vulkan")
            reports.append(doc)
            print(backend, doc["device"], [r["path"] for r in doc["frame"]["routes"]], flush=True)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, AssertionError) as exc:
            failures.append(backend)
            print(f"FAIL {backend}: {exc}. See {output / (backend + '.log')}", flush=True)

    rows = {}
    for doc in reports:
        for group, prefix in ((doc["frame"]["routes"], "Executed / "), (doc["features"], "Device / ")):
            for r in group:
                detail = r["path"] if r["status"] == "full" else r["cause"]
                if r["translation_limited"]:
                    detail = "MoltenVK limit"
                if r["status"] == "degraded":
                    detail += " / " + r["path"]
                rows.setdefault(prefix + r["label"], {})[doc["backend"]] = f'{r["status"]} ({detail})'
    headers = [BACKENDS[b] for b in args.backends]
    lines = ["# Desktop RHI", "", "| Feature | " + " | ".join(headers) + " |",
             "|---" * (1 + len(headers)) + "|"]
    for label, results in rows.items():
        lines.append(f"| {label} | " + " | ".join(results.get(b, "probe failed") for b in headers) + " |")
    for doc in reports:
        lines += ["", f'## {doc["backend"]} · {doc["device"]}', "", doc["api"], ""]
        if "vulkan_runtime" in doc:
            runtime = doc["vulkan_runtime"]
            lines += [f'Driver · {runtime["driver_name"] or "unknown"} {runtime["driver_info"]}',
                      f'Loader API · {runtime["loader_api"] or "unknown"} · Requested · {runtime["requested_api"]} '
                      f'· Device (instance) · {runtime["device_api"]} · Effective · {runtime["effective_api"]}', ""]
            if runtime["driver_path"]:
                lines += [f'Loaded image · `{runtime["driver_path"]}`', ""]
        for r in doc["features"]:
            result = r["probe"]
            evidence = f' · {result["evidence"]} ({result["state"]})' if result["evidence"] else ""
            lines.append(f'- **{r["label"]}** · {r["implementation"]} · {r["cause"]} {r["reason"]}{evidence}')
    (output / "matrix.md").write_text("\n".join(lines) + "\n")
    if failures:
        raise SystemExit(f"Failed probes: {failures}")


if __name__ == "__main__":
    main()
