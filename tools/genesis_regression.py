#!/usr/bin/env python3
"""Record or compare reproducible Player captures. Exit 0 pass, 1 regression, 2 error."""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
import math
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

if __package__:
    from .genesis_bench import _image_metrics, REPO_ROOT
else:
    from genesis_bench import _image_metrics, REPO_ROOT

BACKENDS = ("gl", "vulkan", "metal", "webgpu")
SCHEMA = 1
# A tiny absolute change on a cheap frame should not fail a relative gate.
DEFAULTS = dict(time_pct=25.0, time_ms=0.6, tail_pct=35.0, tail_ms=2.0,
                memory_pct=15.0, memory_mib=4.0, mae=1.5, min_ssim=0.985,
                pixel_delta=8, changed_pct=2.0)
GATES = {"frame_p50_ms": "time", "frame_p95_ms": "tail", "gpu_p50_ms": "time",
         "gpu_p95_ms": "tail", "render_p50_ms": "time", "update_p50_ms": "time",
         "cpu_asset_mib": "memory", "gpu_texture_mib": "memory", "peak_rss_mib": "memory"}


def limits_from(config):
    result = dict(DEFAULTS)
    for key, value in config.items():
        if key not in result or type(value) not in (int, float) or not math.isfinite(value) or value < 0:
            raise ValueError(f"Invalid threshold {key}={value}")
        if value > {"min_ssim": 1, "pixel_delta": 255, "changed_pct": 100, "mae": 255}.get(key, 1e6):
            raise ValueError(f"Threshold out of range: {key}")
        result[key] = value
    return result


def visual(reference, current, heatmap, limits):
    """RGB absolute error, changed area, and mean 8x8 luminance SSIM (population moments)."""
    def rgb(path):
        with Image.open(path) as im:
            if im.format != "PNG" or im.width > 4096 or im.height > 4096 or im.width * im.height > 4096 * 2160:
                raise ValueError("Expected a bounded PNG capture")
            return np.asarray(im.convert("RGB"))

    a, b = rgb(reference), rgb(current)
    if a.shape != b.shape:
        raise ValueError("Image dimensions differ. Refusing to resize a baseline.")
    delta = np.abs(a.astype(np.int16) - b)
    peak = delta.max(axis=2)
    # Amplify differences in dark areas without giving unchanged pixels a color.
    heat = np.stack((np.minimum(peak * 8, 255), np.minimum(peak * 2, 255), peak // 2), axis=2)
    Image.fromarray(heat.astype(np.uint8)).save(heatmap)
    del heat

    def blocks(image):
        luma = image @ np.array([.2126, .7152, .0722], dtype=np.float32)
        h, w = luma.shape
        padded = np.pad(luma, ((0, -h % 8), (0, -w % 8)), mode="edge")
        return padded.reshape(padded.shape[0] // 8, 8, -1, 8)

    x, y = blocks(a), blocks(b)
    axes = (1, 3)
    mx, my = x.mean(axes, keepdims=True), y.mean(axes, keepdims=True)
    x -= mx
    y -= my
    c1, c2 = (255 * .01) ** 2, (255 * .03) ** 2
    lum = (2 * mx * my + c1) / (mx * mx + my * my + c1)
    cov = (2 * (x * y).mean(axes) + c2) / ((x * x).mean(axes) + (y * y).mean(axes) + c2)
    result = dict(mae=float(delta.mean()), worst=int(peak.max()),
                  changed_pct=100 * float((peak > limits["pixel_delta"]).mean()),
                  ssim=float(np.clip((lum[:, 0, :, 0] * cov).mean(), -1, 1)))
    result["failures"] = [name for name in ("mae", "changed_pct") if result[name] > limits[name]]
    if result["ssim"] < limits["min_ssim"]:
        result["failures"].append("ssim")
    return result


def summarize(profile, samples):
    rows = profile["frames"]
    if len(rows) != samples or profile["elapsed_ms"] <= 0:
        raise ValueError("Incomplete timing sample")
    if any(b["index"] <= a["index"] for a, b in zip(rows, rows[1:])):
        raise ValueError("Duplicate or out-of-order frame")
    gpu = [f for f in rows if f["gpu_ms"] is not None]
    sources = {f["gpu_source"] for f in gpu}
    # A handful of late/invalid timestamp queries cannot represent a whole run.
    gpu_ok = len(gpu) >= math.ceil(samples * .8) and len(sources) == 1
    rss = profile["peak_rss_bytes"]
    numbers = dict(peak_rss_mib=rss / 2**20 if rss is not None else None,
                   fps=1000 * samples / profile["elapsed_ms"],
                   cpu_asset_mib=profile["cpu_asset_bytes"] / 2**20,
                   gpu_texture_mib=max(f["gpu_texture_bytes"] for f in rows) / 2**20,
                   draws=float(np.median([f["draw_calls"] for f in rows])),
                   triangles=float(np.median([f["triangles"] for f in rows])))
    for label, field in (("frame", "wall_ms"), ("render", "render_ms"), ("update", "update_ms"), ("gpu", "gpu_ms")):
        values = [r[field] for r in rows if r[field] is not None]
        if any(not math.isfinite(v) or v < 0 for v in values):
            raise ValueError(f"Invalid timing for {label}")
        if label == "gpu" and not gpu_ok:
            numbers["gpu_p50_ms"] = numbers["gpu_p95_ms"] = None
        else:
            p50, p95 = np.percentile(values, [50, 95])
            numbers[label + "_p50_ms"] = float(p50)
            numbers[label + "_p95_ms"] = float(p95)
    extra = {}
    if "post_output" in rows[0]:
        extra["post"] = dict(draws=max(r["post_draws"] for r in rows),
                             targets=max(r["post_targets"] for r in rows),
                             target_bytes=max(r["post_target_bytes"] for r in rows),
                             write_bytes=max(r["post_write_bytes"] for r in rows),
                             capture_bytes=max(r["capture_bytes"] for r in rows),
                             outputs=sorted({r["post_output"] for r in rows}))
    return dict(**extra, metrics=numbers, gpu_samples=len(gpu), gpu_source=sorted(sources) if gpu else [rows[0]["gpu_source"]],
                pipeline=profile["pipeline"], scene_sizes=sorted({f'{r["scene_size"][0]}x{r["scene_size"][1]}' for r in rows}),
                dynamic_resolution=profile["dynamic_resolution"], device=profile["device"])


def compare_performance(base, now, limits):
    if base["device"] != now["device"]:
        raise ValueError("Device changed. Record a separate baseline for this device.")
    failures = []
    if base["metrics"]["gpu_p50_ms"] is not None:
        if now["metrics"]["gpu_p50_ms"] is None:
            failures.append("GPU timing lost")
        elif now["gpu_source"] != base["gpu_source"]:
            raise ValueError("GPU timing source changed")
    for field in ("pipeline", "scene_sizes", "dynamic_resolution"):
        if base[field] != now[field]:
            failures.append(field)
    for key, group in GATES.items():
        before, after = base["metrics"][key], now["metrics"][key]
        if before is None or after is None:
            if before is not None and key == "peak_rss_mib":
                failures.append("RSS unavailable")
            continue
        floor = limits[group + ("_mib" if group == "memory" else "_ms")]
        if after - before > max(floor, before * limits[group + "_pct"] / 100):
            failures.append(key)
    return failures


def measure(args, backend, folder):
    """One isolated session, fixed sequence. Time out even if a driver stops replying."""
    with tempfile.TemporaryDirectory(prefix="genesis-regression-") as scratch:
        scene = args.target
        params = dict(width=args.width, height=args.height, headless=True, fixed_dt=1 / 60,
                      seed=args.seed, save_root=scratch)
        if scene.suffix == ".gpkg":
            params.update(package=str(scene), asset_root=scratch)
        elif scene.name.endswith(".scene.json"):
            root = args.assets or (scene.parent.parent if scene.parent.name == "scenes" else scene.parent)
            params.update(scene=str(scene), asset_root=str(root))
        else:
            params.update(project=str(scene))
        shot = folder / (backend + ".png")
        requests = [dict(op="open", params=params),
                    dict(op="profile", warmup=args.warmup, samples=args.samples),
                    dict(op="capture", path=str(shot)), dict(op="inspect"), dict(op="close")]
        data = "".join(json.dumps(dict(id=i, **req)) + "\n" for i, req in enumerate(requests))
        proc = subprocess.run([str(args.player), "--playtest-ipc", "--backend", backend],
                              input=data, capture_output=True, timeout=120, text=True, errors="replace")
        replies = [json.loads(line) for line in proc.stdout.splitlines()]
        for i, reply in enumerate(replies):
            if reply.get("id") != i or not reply.get("ok"):
                raise ValueError(reply.get("error", f"Invalid Player response #{i}"))
            if reply.get("script_errors") or reply.get("last_scene_error"):
                raise ValueError(f'Script/scene error: {reply.get("script_errors") or reply["last_scene_error"]}')
        if proc.returncode or len(replies) != len(requests):
            raise RuntimeError(f"Player exited {proc.returncode}: {proc.stderr[-500:]}")
        opened, profile, capture, _, _ = replies
        actual = opened["backend"].lower()
        if ("gl" if actual == "opengl" else actual) != backend:
            raise ValueError(f"Requested {backend}, Player selected {actual}")
        if (capture["width"], capture["height"]) != (args.width, args.height) or not shot.is_file():
            raise ValueError("Missing or wrong-sized capture")
        if capture["frame"] != opened["frame"] + args.warmup + args.samples:
            raise ValueError("Unexpected capture tick")
        write_json(folder / (backend + ".frames.json"), profile)
        result = summarize(profile, args.samples)
        result.update(image=_image_metrics(shot), blank=capture["is_blank"], tick=capture["frame"])
        return result


def write_json(path, doc):
    data = json.dumps(doc, allow_nan=False, ensure_ascii=False, indent=2) + "\n"
    with tempfile.NamedTemporaryFile("w", dir=path.parent, encoding="utf-8", delete=False) as f:
        f.write(data)
    os.replace(f.name, path)


def run(args):
    backends = list(BACKENDS) if args.all_backends else [args.backend]
    if not args.target.exists() or not args.player.is_file():
        raise ValueError("Target or genesis_player is missing")
    if args.assets and not args.target.name.endswith(".scene.json"):
        raise ValueError("--assets is only valid with a standalone .scene.json")
    if not (0 <= args.warmup <= 600 and 5 <= args.samples <= 600 and 0 <= args.seed <= 0xffffffff and
            64 <= args.width <= 4096 and 64 <= args.height <= 2160):
        raise ValueError("Expected 64..4096 x 64..2160, warmup 0..600, samples 5..600 and a uint32 seed")
    limits = limits_from(json.loads(args.limits.read_text()) if args.limits else {})
    config = dict(target=args.target.name, backends=backends, width=args.width, height=args.height,
                  seed=args.seed, warmup=args.warmup, samples=args.samples, hz=60,
                  platform=platform.system(), architecture=platform.machine())
    root = args.out
    baseline = root / "baseline.json"
    base = None
    if args.mode == "record":
        if baseline.exists() and not args.replace:
            raise ValueError("Baseline exists. Use --replace to approve a new one.")
    else:
        if args.replace:
            raise ValueError("--replace is only valid for record")
        if not baseline.is_file():
            raise ValueError("No baseline. Record one before comparing.")
        base = json.loads(baseline.read_text())
        if base["schema"] != SCHEMA or base["config"] != config or base["status"] != "recorded":
            raise ValueError("Baseline configuration differs. Check target, size, seed, frames, platform and backends.")
        if not base["run"].startswith("run-") or Path(base["run"]).name != base["run"]:
            raise ValueError("Invalid baseline directory")
    folder = Path(tempfile.mkdtemp(prefix="run-", dir=root))
    doc = dict(schema=SCHEMA, config=config, limits=limits, mode=args.mode,
               run=folder.name, timestamp=datetime.now(timezone.utc).isoformat(timespec="seconds"),
               baseline=base["run"] if base else None, results={})
    first = backends[0]
    for backend in backends:
        item = dict(failures=[])
        doc["results"][backend] = item
        try:
            item.update(measure(args, backend, folder))
            if item["blank"]:
                item["failures"].append("blank capture")
            if base:
                old = base["results"][backend]
                item["previous"] = old["metrics"]
                item["diff"] = visual(root / base["run"] / (backend + ".png"), folder / (backend + ".png"),
                                      folder / (backend + ".diff.png"), limits)
                item["failures"].extend(item["diff"]["failures"])
                item["failures"].extend(compare_performance(old, item, limits))
            if backend != first:
                item["parity"] = visual(folder / (first + ".png"), folder / (backend + ".png"),
                                        folder / (backend + ".parity.png"), limits)
                item["failures"].extend("parity " + k for k in item["parity"]["failures"])
        except (OSError, ValueError, RuntimeError, KeyError, TypeError, subprocess.TimeoutExpired) as exc:
            item["error"] = str(exc)[:800]
    failed = any(r["failures"] for r in doc["results"].values())
    broken = any("error" in r for r in doc["results"].values())
    doc["status"] = "error" if broken else "failed" if failed else "recorded" if not base else "passed"
    write_json(folder / "report.json", doc)
    if doc["status"] == "recorded":
        write_json(baseline, doc)
    write_json(root / "latest.json", doc)
    return doc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("record", "compare"))
    parser.add_argument("target", type=Path, help="Scene JSON, .gpkg or project")
    parser.add_argument("--assets", type=Path)
    parser.add_argument("--player", type=Path, default=REPO_ROOT / "build/bin/genesis_player")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--replace", action="store_true")
    parser.add_argument("--limits", type=Path, help="JSON threshold overrides")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--backend", choices=BACKENDS, default="metal" if sys.platform == "darwin" else "gl")
    group.add_argument("--all-backends", action="store_true")
    for key, default in dict(width=960, height=540, warmup=30, samples=90, seed=42).items():
        parser.add_argument("--" + key, type=int, default=default)
    args = parser.parse_args()
    try:
        for key in ("target", "assets", "out", "player"):
            if getattr(args, key):
                setattr(args, key, getattr(args, key).resolve())
        args.out.mkdir(parents=True, exist_ok=True)
        # Prevent concurrent recorders from both observing a missing baseline.
        with (args.out / ".lock").open("a") as lock:
            if os.name == "posix":
                import fcntl
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            doc = run(args)
        print(json.dumps(doc, allow_nan=False))
        return {"passed": 0, "recorded": 0, "failed": 1, "error": 2}[doc["status"]]
    except (ValueError, OSError, TypeError, KeyError, AttributeError) as exc:
        print(json.dumps(dict(status="error", error=str(exc))))
        return 2


if __name__ == "__main__":
    sys.exit(main())
