#!/usr/bin/env python3
"""Render the same studio scene in Genesis, Three.js and Filament. See docs/M11_REFERENCE.md."""
from __future__ import annotations

import argparse
import base64
import contextlib
import functools
import gzip
import hashlib
import http.server
import io
import json
import math
import platform
from pathlib import Path
import shutil
import tarfile
import tempfile
import threading
import urllib.request

import numpy as np
from PIL import Image

if __package__:
    from . import genesis_pack, genesis_regression as reg, genesis_web
    from .render_reference.gallery import gallery
else:
    import genesis_pack
    import genesis_regression as reg
    import genesis_web
    from render_reference.gallery import gallery

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools/render_reference"
ASSETS = ROOT / "assets"
STUDIO = ASSETS / "scenes/pbr_reference.scene.json"
KTX = TOOLS / "small_equirect_ibl.ktx"
SIZE = (960, 540)
ENGINES = ("genesis", "three", "filament")
CASES = {
    "helmet": None,
    "gallery": ("gallery.glb", 1.0, [0, 0, 0]),
    "car": ("gtr.glb", 3.1, [12, 52, 0]),
    "character": ("1794802621_6397313850.glb", 1.95, [0, -75, 0]),
}
# Only the listed files are read. No npm install, lifecycle scripts or remote page content.
PACKAGES = {
    "three": ("0.188.0",
              "GaivmqgAanchd5Jcw3qV2BY6HwWjkJsYDIuG7MHFNAiVFqrJJjgUtZR+wfCNNIfoWb7pFGcI5nywzfeyvCamYg==",
              ["build/three.core.js", "build/three.module.js", "examples/jsm/loaders/GLTFLoader.js",
               "examples/jsm/loaders/HDRLoader.js", "examples/jsm/utils/BufferGeometryUtils.js",
               "examples/jsm/utils/SkeletonUtils.js"]),
    "filament": ("1.53.4",
                 "bcQVVBvFVPmd2zofnJGMcy5QRs/AcIAXn/ffGwnEi4WbyrLPAdEhiCAgndz40fceD3lQpNBmKa6jfapArGiFKQ==",
                 ["filament.js", "filament.wasm"]),
}


def dependency(cache, name, fetch):
    version, digest, files = PACKAGES[name]
    filename = f"{name}-{version}.tgz"
    path = cache / filename
    if not path.is_file():
        if not fetch:
            raise ValueError(f"Missing {path}. Use --fetch to cache the pinned npm releases.")
        with urllib.request.urlopen(f"https://registry.npmjs.org/{name}/-/{filename}", timeout=45) as resp:
            payload = resp.read(16 * 1024 * 1024)
    else:
        payload = path.read_bytes()
    if hashlib.sha512(payload).digest() != base64.b64decode(digest):
        raise ValueError(f"Integrity mismatch for {filename}")
    if not path.is_file():
        cache.mkdir(parents=True, exist_ok=True)
        path.write_bytes(payload)
    # Use the actual bytes that passed the integrity check, even if another process updates the cache.
    with tarfile.open(fileobj=io.BytesIO(payload), mode="r:gz") as tar:
        return {f.removeprefix("examples/jsm/"): tar.extractfile("package/" + f).read() for f in files}


def matrix(transform):
    # Genesis transform.setEulerDegrees: Ry * Rx * Rz, glTF column vectors.
    pitch, yaw, roll = map(math.radians, transform["euler"])
    if roll != 0:
        raise ValueError("The reference rig does not support roll")
    c, s, p, q = math.cos(yaw), math.sin(yaw), math.cos(pitch), math.sin(pitch)
    m = np.array([[c, s*q, s*p, 0], [0, p, -q, 0], [-s, c*q, c*p, 0], [0, 0, 0, 1.]])
    m[:3, :3] *= transform.get("scale", [1, 1, 1])
    m[:3, 3] = transform.get("position", [0, 0, 0])
    return m


def fixture(case):
    scene = json.loads(STUDIO.read_text())
    camera, key, rim, subject = scene["entities"]
    if CASES[case]:
        model, scale, angles = CASES[case]
        scene["name"] = "PBR Reference / " + case
        subject["mesh"]["model"] = "models/" + model
        subject["transform"].update(scale=[scale]*3, euler=angles)
    env, render = scene["environment"], scene["render"]
    if (camera["transform"] != {"position": [0, 0, 4]} or not env["ibl"] or env["skybox"]
            or env["rotation"] or render["tonemap"] != "none" or render["exposure"] != 1
            or render["pipeline"] != "forward" or render["ambient_intensity"] or render["vignette"]
            or render["saturation"] != 1 or render["gamma"] != 2.2
            or any(render[k] for k in ("shadows", "taa", "ssao", "bloom", "framegraph"))
            or render["dynamic_resolution"] or render["render_scale"] != 1):
        raise ValueError("Reference camera / lighting / exposure contract changed")
    lights = []
    for light in (key, rim):
        desc = light["components"]["light"]
        if desc["type"] != "directional":
            raise ValueError("Expected directional studio lights")
        lights.append(dict(direction=(-matrix(light["transform"])[:3, 2]).tolist(),
                           intensity=desc["intensity"], color=desc["color"][:3]))
    spec = dict(camera=dict(camera["components"]["camera"], eye=camera["transform"]["position"]),
                matrix=matrix(subject["transform"]).T.flatten().tolist(), lights=lights, ibl=env["intensity"])
    model = subject["mesh"]["model"]
    hdr = env["hdr"]
    contents = {"scenes/reference.scene.json": json.dumps(scene, indent=2).encode(),
                model: gallery() if case == "gallery" else (ASSETS / model).read_bytes(), hdr: (ASSETS / hdr).read_bytes()}
    # cmgen output must be invalidated when the source panorama changes.
    if (hashlib.sha256(contents[hdr]).hexdigest() != "cdc65493180c616b9276ff6192b6c23a473eddbc011e80e58dc7a42d7f02d8c9"
            or hashlib.sha256(KTX.read_bytes()).hexdigest() != "2955cc0dd17f9ea32de7c25b32196f41a8e67c3eaf5a1a899c0ed5e1d32c66f6"):
        raise ValueError("Rebuild the Filament IBL for the changed HDR")
    return spec, contents


def stage(site, out, case, packages):
    spec, contents = fixture(case)
    manifest = dict(name=case, scene="scenes/reference.scene.json", version_format=1,
                    files=[dict(path=k, size=len(v)) for k, v in contents.items()])
    package = out / f"{case}.gpkg"
    genesis_pack.write_package(package, manifest, contents.items())
    result = genesis_web.publish(package, site / "genesis", ROOT / "build-web/bin", *SIZE)
    if not result["ok"]:
        raise ValueError(result["error"])
    glb = next(v for k, v in contents.items() if k.endswith(".glb"))
    hdr = next(v for k, v in contents.items() if k.endswith(".hdr"))
    for name in ("three", "filament"):
        dst = site / name
        for path, data in packages[name].items():
            (dst / path).parent.mkdir(exist_ok=True, parents=True)
            (dst / path).write_bytes(data)
        (dst / "model.glb").write_bytes(glb)
        (dst / "spec.json").write_text(json.dumps(spec))
        shutil.copyfile(TOOLS / "viewer.js", dst / "viewer.js")
        if name == "three":
            (dst / "light.hdr").write_bytes(hdr)
            script = '<script type="importmap">{"imports":{"three":"./build/three.module.js"}}</script>'
        else:
            shutil.copyfile(KTX, dst / "light.ktx")
            script = '<script src="filament.js"></script>'
        (dst / "index.html").write_text('<!doctype html><link rel="icon" href="data:,"><style>body{margin:0}canvas{display:block}</style>'
            f'<canvas width="{SIZE[0]}" height="{SIZE[1]}"></canvas>{script}<script type="module" src="viewer.js"></script>')
    hashes = {k: hashlib.sha256(v).hexdigest() for k, v in contents.items()}
    return dict(spec=spec, hashes=hashes,
                package_bytes=package.stat().st_size, results={})


class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


@contextlib.contextmanager
def serve(site):
    factory = functools.partial(Handler, directory=str(site))
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), factory) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}"
        finally:
            server.shutdown()
            thread.join()


def footprint(folder):
    files = [p for p in folder.rglob("*") if p.is_file() and p.name != "serve.sh"]
    return dict(bytes=sum(p.stat().st_size for p in files),
                gzip_bytes=sum(len(gzip.compress(p.read_bytes(), compresslevel=9)) for p in files))


def capture(browser, base, engine, out, warmup, samples):
    page = browser.new_page(viewport=dict(zip(("width", "height"), SIZE)), device_scale_factor=1)
    errors = []
    page.on("pageerror", lambda e: errors.append(str(e)))
    page.on("response", lambda resp: errors.append(f"{resp.status} {resp.url}") if not resp.ok else None)
    page.add_init_script("window.addEventListener('error', e => {window.referenceError = e.message || 'Page error'})")
    try:
        page.goto(f"{base}/{engine}/index.html", timeout=60000)
        data = page.evaluate((TOOLS / "measure.js").read_text(), dict(warmup=warmup, samples=samples))
        if data["size"] != list(SIZE) or data["api"] != ("webgpu" if engine == "genesis" else "webgl2"):
            raise ValueError(f"Unexpected canvas or graphics backend on {engine}")
        if data["skipped"] or len(data["intervals"]) != samples or min(data["intervals"]) <= 0:
            raise ValueError(f"Invalid frame sequence on {engine}")
        # The V8 heap and backing stores are distinct. Neither is total GPU / process memory.
        session = page.context.new_cdp_session(page)
        heap = session.send("Runtime.getHeapUsage")
        data["js_heap_bytes"] = heap["usedSize"]
        data["backing_store_bytes"] = heap.get("backingStorageSize")
        page.screenshot(path=str(out / (engine + ".png")))
        if errors:
            raise ValueError(str(errors))
        data["p50_ms"], data["p95_ms"] = np.percentile(data["intervals"], [50, 95]).tolist()
        return data
    finally:
        page.close()


def foreground(file):
    with Image.open(file) as im:
        if im.size != SIZE:
            raise ValueError(f"Unexpected screenshot dimensions {file}")
        pixels = np.array(im.convert("RGB"), dtype=np.int16)
    mask = pixels.max(axis=2) > 9
    if not .05 < mask.mean() < .95 or pixels[mask].std() < 5:
        raise ValueError(f"Missing subject, blank or clipped capture {file}")
    return pixels, mask


def compare(out, name):
    reference = out / "genesis.png"
    candidate = out / f"{name}.png"
    a, ma = foreground(reference)
    b, mb = foreground(candidate)
    iou = (ma & mb).sum() / (ma | mb).sum()
    if iou < .97:
        raise ValueError(f"Check the camera and geometry in {out}: {name} foreground IoU {iou:.4f}")
    # Regression gates apply to repeated runs of one renderer. Different BRDFs
    # and color transforms are expected here; keep the raw descriptive metrics.
    values = reg.visual(reference, candidate, out / f"{name}.diff.png", reg.DEFAULTS)
    del values["failures"]
    values.update(iou=float(iou), foreground_mae=float(np.abs(a[ma | mb] - b[ma | mb]).mean()))
    return values


def native_capture(args, out, case):
    root = out / "native"
    root.mkdir()
    config = argparse.Namespace(mode="record", target=out / f"{case}.gpkg", out=root,
        player=ROOT / "build/bin/genesis_player", assets=None, replace=False, limits=None,
        all_backends=args.native == "all", backend=args.native, seed=42, width=SIZE[0], height=SIZE[1],
        samples=args.samples, warmup=args.warmup)
    doc = reg.run(config)
    if doc["status"] != "recorded":
        raise ValueError(f"Native checks failed, see {root / 'latest.json'}")
    return {key: r["metrics"] for key, r in doc["results"].items()}


def write_report(folder, report):
    reg.write_json(folder / "report.json", report)
    data = json.dumps(report, allow_nan=False).replace("<", r"\u003c")
    template = (TOOLS / "report.html").read_text(encoding="utf-8")
    (folder / "index.html").write_text(template.replace("/*REPORT*/", data), encoding="utf-8")


def run(args):
    from playwright.sync_api import sync_playwright

    packages = {name: dependency(args.cache, name, args.fetch) for name in PACKAGES}
    args.out.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="run-", dir=args.out)).resolve()
    print(folder, flush=True)
    with sync_playwright() as pw:
        browser = pw.chromium.launch(channel="chrome", headless=True)
        report = dict(browser=browser.version, platform=platform.platform(), size=SIZE,
                      web_player_sha256=hashlib.sha256((ROOT/"build-web/bin/genesis_web_player.wasm").read_bytes()).hexdigest(),
                      warmup=args.warmup, samples=args.samples,
                      versions={k: v[0] for k, v in PACKAGES.items()}, cases={})
        for case in args.case or CASES:
            out = folder / case
            out.mkdir()
            with tempfile.TemporaryDirectory() as tmp:
                site = Path(tmp)
                item = report["cases"][case] = stage(site, out, case, packages)
                with serve(site) as url:
                    for name in ENGINES:
                        result = capture(browser, url, name, out, args.warmup, args.samples)
                        result.update(footprint(site / name))
                        if name != "genesis":
                            result["difference"] = compare(out, name)
                        item["results"][name] = result
                        print(case, name, result["device"], result["p95_ms"], flush=True)
            if args.native:
                item["native"] = native_capture(args, out, case)
            reg.write_json(folder / "report.json", report)
        browser.close()
    write_report(folder, report)
    print(folder / "index.html")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--case", choices=list(CASES), action="append")
    parser.add_argument("--out", type=Path, default=ROOT / "build/reference")
    parser.add_argument("--cache", type=Path, default=ROOT / "build/reference/cache")
    parser.add_argument("--fetch", action="store_true")
    parser.add_argument("--native", choices=[*reg.BACKENDS, "all"], help="also record a native Player baseline")
    parser.add_argument("--warmup", type=int, default=30)
    parser.add_argument("--samples", type=int, default=90)
    args = parser.parse_args()
    if args.case and len(set(args.case)) != len(args.case):
        parser.error("Select each case only once")
    if not (0 <= args.warmup <= 600 and 5 <= args.samples <= 600):
        parser.error("Expected warmup 0..600 and samples 5..600")
    run(args)
