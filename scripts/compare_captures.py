#!/usr/bin/env python3
"""Check non-black captures and report cross-backend pixel differences.

Usage: python3 scripts/compare_captures.py ARTIFACT_DIR [report.json]
Files are named <backend>_<scene>.png (gl, vulkan, webgpu, metal).
"""
import json
import os
import sys
from PIL import Image, ImageChops, ImageStat

ROOT = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "artifacts/verification/final")
OUT = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else os.path.join(ROOT, "capture_report.json")
BACKENDS = ("gl", "vulkan", "webgpu", "metal")
captures = {}
report = {"directory": ROOT, "captures": {}, "comparisons": [], "failures": []}
for name in sorted(os.listdir(ROOT)):
    if not name.endswith(".png") or "_" not in name:
        continue
    backend, scene = name[:-4].split("_", 1)
    if backend not in BACKENDS:
        continue
    path = os.path.join(ROOT, name)
    with Image.open(path) as image:
        rgba = image.convert("RGBA")
        stat = ImageStat.Stat(rgba)
        extrema = rgba.getextrema()
        mean = sum(stat.mean[:3]) / 3.0
        variance = sum(stat.var[:3]) / 3.0
        black = all(high <= 2 for _, high in extrema[:3])
        info = {"path": path, "width": rgba.width, "height": rgba.height,
                "mean_rgb_255": mean, "variance": variance, "nonblack": not black and variance > 0.001}
        captures[(backend, scene)] = (path, rgba.copy())
        report["captures"][name] = info
        if not info["nonblack"]:
            report["failures"].append("black or flat capture: " + name)
for (backend_a, scene), (path_a, image_a) in sorted(captures.items()):
    for backend_b in BACKENDS:
        key = (backend_b, scene)
        if key not in captures or BACKENDS.index(backend_b) <= BACKENDS.index(backend_a):
            continue
        path_b, image_b = captures[key]
        if image_a.size != image_b.size:
            report["failures"].append("size mismatch: %s/%s %s" % (backend_a, backend_b, scene))
            continue
        diff = ImageChops.difference(image_a, image_b)
        stat = ImageStat.Stat(diff)
        mean = sum(stat.mean) / 4.0
        comparison = {"scene": scene, "a": backend_a, "b": backend_b,
                      "mean_abs_255": mean, "max_channel_255": max(high for _, high in diff.getextrema())}
        report["comparisons"].append(comparison)
with open(OUT, "w") as handle:
    json.dump(report, handle, indent=2)
print(json.dumps(report, indent=2))
sys.exit(1 if report["failures"] else 0)
