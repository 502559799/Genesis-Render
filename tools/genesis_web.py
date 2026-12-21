"""Static WebGPU publication. Build the browser Player once, then stage saved games."""
import html
import json
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

if __package__:
    from .mobile_assets import inspect_lua_package
else:
    from mobile_assets import inspect_lua_package


PLAYER = "genesis_web_player"
RUNTIME = [f"{PLAYER}.{ext}" for ext in ("js", "wasm", "data")]
FILES = {"index.html", "game.gpkg", "serve.sh", *RUNTIME}
MARKER = "genesis-web-player"


def _runtime(folder):
    hint = "Run bash scripts/build_web_player.sh or specify --runtime-dir."
    shell = folder / f"{PLAYER}.html"
    for path in [shell, *(folder / name for name in RUNTIME)]:
        if not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Missing or empty Web Player file: {path}. {hint}")
    text = shell.read_text(encoding="utf-8")
    with (folder / RUNTIME[1]).open("rb") as f:
        if (f.read(8) != b"\0asm\1\0\0\0" or MARKER not in text or "</head>" not in text
                or RUNTIME[0] not in text or "GENESIS_DEFAULT_PACKAGE" not in text):
            raise ValueError(f"Invalid or outdated Web Player in {folder}. {hint}")
    return text


def _check_scene(scene, name, read):
    if not isinstance(scene.get("entities", []), list):
        raise ValueError(f"{name}: expected an entities array")
    for node in scene.get("entities", []):
        if not isinstance(node, dict) or not isinstance(node.get("components", {}), dict):
            raise ValueError(f"{name}: invalid scene entity")
        components = node.get("components", {})
        capture = components.get("camera_capture", components.get("CameraCaptureComponent"))
        if isinstance(capture, dict) and capture.get("enabled", True):
            raise ValueError(f"{name}: Web Player does not support live camera capture")
        script = components.get("script", node.get("script"))
        language = (script if isinstance(script, dict) else node).get("language", "lua")
        if str(language).lower() in ("js", "javascript"):
            raise ValueError(f"{name}: Web Player does not support JavaScript components")
        for key in ("video", "video_player"):
            if key in components:
                item = components[key]
                if not isinstance(item, dict) or not item.get("poster"):
                    raise ValueError(f"{name}: Web Player cannot decode video; provide a poster texture")
                try:
                    read(str(item["poster"]).removeprefix("res://"))
                except KeyError as exc:
                    raise ValueError(f"{name}: missing video poster {item['poster']}") from exc


def _check_destination(dst):
    if not dst.exists():
        return
    if not dst.is_dir():
        raise ValueError(f"Not an output directory: {dst}")
    items = list(dst.iterdir())
    if items and (any(p.name not in FILES or p.is_symlink() or not p.is_file() for p in items)
                  or not (dst / "index.html").is_file()
                  or MARKER not in (dst / "index.html").read_text(encoding="utf-8")):
        raise ValueError("Choose an empty folder or a previous Genesis Web export without unrelated files.")


def _publish(src, dst, runtime, width, height):
    shell = _runtime(runtime)
    package = src.is_file() and src.suffix.lower() == ".gpkg"
    if src.is_file() and src.name == "genesis.project.json":
        src = src.parent
    if dst == src or dst in src.parents or dst == runtime or dst in runtime.parents:
        raise ValueError("Web output cannot replace the source or runtime.")
    project = {}
    if not package:
        manifest = src / "genesis.project.json"
        if not manifest.is_file():
            raise ValueError(f"Expected a saved project or .gpkg: {src}")
        project = json.loads(manifest.read_text(encoding="utf-8"))
        if not isinstance(project, dict) or not isinstance(project.get("asset_root", "."), str):
            raise ValueError("Invalid project manifest")
        assets = (src / project.get("asset_root", ".")).resolve()
        if src in dst.parents or dst == assets or assets in dst.parents or dst in assets.parents:
            raise ValueError("Choose an output folder outside the project and asset root.")
    _check_destination(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".genesis-web-", dir=dst.parent) as work:
        stage = Path(work) / "site"
        stage.mkdir()
        game = stage / "game.gpkg"
        if package:
            shutil.copyfile(src, game)
        else:
            proc = subprocess.run([sys.executable, "-B", str(Path(__file__).with_name("genesis_cli.py")),
                                   "pack", str(src), "-o", str(game)], capture_output=True, text=True)
            if proc.returncode:
                raise ValueError(f"Project pack failed: {proc.stderr or proc.stdout}")
        meta, embedded, _, _, _read = inspect_lua_package(game, "Web", _check_scene)
        del _read  # release the package payload before copying the runtime
        project = project or embedded
        window = project.get("window", meta.get("window", {}))
        if not isinstance(window, dict):
            raise ValueError("Invalid window settings")
        width = window.get("width", 960) if width is None else width
        height = window.get("height", 540) if height is None else height
        if not all(type(n) is int and 1 <= n <= 8192 for n in (width, height)):
            raise ValueError("Web dimensions must be integers between 1 and 8192.")
        title = str(window.get("title") or project.get("name") or meta.get("name") or src.stem)
        boot = (f'<script>window.GENESIS_DEFAULT_PACKAGE="./game.gpkg";'
                f'window.GENESIS_DEFAULT_WIDTH={width};window.GENESIS_DEFAULT_HEIGHT={height};</script>')
        page = shell.replace("</head>", boot + "</head>", 1).replace(
            "<title>Genesis WebGPU Player</title>", f"<title>{html.escape(title)} · Genesis WebGPU</title>", 1)
        (stage / "index.html").write_text(page, encoding="utf-8")
        for name in RUNTIME:
            shutil.copyfile(runtime / name, stage / name)
        serve = stage / "serve.sh"
        serve.write_text('#!/bin/sh\nset -eu\ncd "$(dirname "$0")"\nport="${1:-8080}"\n'
                         'echo "Open http://127.0.0.1:${port}/"\n'
                         'exec python3 -m http.server "$port" --bind 127.0.0.1\n', encoding="utf-8")
        serve.chmod(0o755)
        # Only replace a known, dedicated site after all potentially slow work has succeeded.
        _check_destination(dst)
        previous = Path(work) / "previous"
        if dst.exists():
            dst.rename(previous)
        try:
            stage.rename(dst)
        except OSError:
            if previous.exists():
                previous.rename(dst)
            raise
    return {"ok": True, "out_dir": str(dst), "product": str(dst / "index.html"),
            "index_html": str(dst / "index.html"), "gpkg": str(dst / game.name),
            "gpkg_bytes": (dst / game.name).stat().st_size, "runtime_bundled": True,
            "runtime_files": RUNTIME, "window": {"width": width, "height": height, "title": title},
            "serve_command": shlex.join(["sh", str(dst / "serve.sh")])}


def publish(target, out_dir, runtime_dir, width=None, height=None):
    try:
        return _publish(target.resolve(), out_dir.resolve(), runtime_dir.resolve(), width, height)
    except (OSError, ValueError, IndexError, struct.error) as exc:
        return {"ok": False, "runtime_bundled": False, "error": str(exc)}


def preview(args):
    """Keep the server in the Editor-owned process group until Stop or shutdown."""
    import functools
    import http.server
    import webbrowser

    class Handler(http.server.SimpleHTTPRequestHandler):
        def end_headers(self):
            self.send_header("Cache-Control", "no-store")
            super().end_headers()

        def send_head(self):
            path = Path(self.translate_path(self.path))
            if path == site:
                path = site / "index.html"
            if path.parent != site or path.name not in FILES or path.is_symlink() or not path.is_file():
                self.send_error(404)
                return None
            self.path = "/" + path.name
            return super().send_head()

    try:
        site = Path(args.directory).resolve()
        _check_destination(site)
        if not all((site / name).is_file() for name in FILES):
            raise ValueError("Incomplete Web export. Export the saved game again.")
        with http.server.ThreadingHTTPServer(("127.0.0.1", args.port),
                                             functools.partial(Handler, directory=str(site))) as server:
            url = f"http://127.0.0.1:{server.server_port}/"
            print(url, flush=True)
            if args.open_browser:
                webbrowser.open(url)
            server.serve_forever()
    except (ValueError, OSError, OverflowError) as exc:
        print(f"Cannot preview Web export: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 0
