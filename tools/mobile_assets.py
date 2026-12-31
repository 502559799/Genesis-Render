"""Validate the actual mobile payload, regardless of whether it came from Editor or CLI."""
import contextlib
import hashlib
import io
import json
import math
import sys
import zlib
from pathlib import Path

if __package__:
    from .genesis_pack import BUILTIN_GAME_FORMAT, read_package, validate_builtin_game, write_package
    from .mobile_formats import adapt_formats
    from .mobile_splats import adapt_splats, collect_splats
    from .mobile_video import adapt_videos, video_source
else:
    from genesis_pack import BUILTIN_GAME_FORMAT, read_package, validate_builtin_game, write_package
    from mobile_formats import adapt_formats
    from mobile_splats import adapt_splats, collect_splats
    from mobile_video import adapt_videos, video_source


def _object(raw, name):
    try:
        doc = json.loads(raw)
    except ValueError as exc:
        raise ValueError(f"{name}: {exc}") from exc
    if not isinstance(doc, dict):
        raise ValueError(f"{name}: expected a JSON object")
    return doc


def _width(value):
    return type(value) in (float, int) and abs(value) <= 3.4028234663852886e38


def _migrate_scene(scene, path, read, changes, videos):
    # Match selectMedia/mediaWidth in scene_loader.cpp. A nonuniformly
    # stretched rectangle is not representable by a width-only component.
    sprites = ("sprite", "frame_animation", "sequence_frame", "sprite_animation", "sequence_frame_animation")
    if not isinstance(scene.get("entities", []), list):
        raise ValueError(f"{path}: expected an entities array")
    for i, node in enumerate(scene.get("entities", [])):
        components = node.get("components", {}) if isinstance(node, dict) else {}
        if not isinstance(components, dict):
            continue
        for group in (sprites + ("sequence", "sequence_animation"), ("video", "video_player")):
            kind = next((k for k in group if isinstance(components.get(k), dict) or
                         (k not in sprites and isinstance(components.get(k), str))), None)
            if not kind:
                continue
            item = components[kind]
            where = f"{path}: entities[{i}].components.{kind}"
            if kind in ("video", "video_player"):
                source = video_source(item, where, read)
                if source:
                    videos.setdefault(source, where)
            if not isinstance(item, dict):
                continue
            key = "size" if "size" in item else "width"
            if key not in item or _width(item[key]):
                continue
            size = item[key]
            where += "." + key
            if not (isinstance(size, list) and len(size) == 2 and all(_width(v) and v > 0 for v in size)):
                raise ValueError(f"{where}: expected a numeric width or a positive [width, height]")
            texture = item.get("texture")
            if (not isinstance(texture, str) or not texture or kind not in sprites or
                    any(item.get(k) for k in ("sequence", "sequence_animation", "frames"))):
                raise ValueError(f"{where}: cannot infer frame aspect ratio; specify a scalar width")
            try:
                from PIL import Image
                with Image.open(io.BytesIO(read(texture.removeprefix("res://")))) as image:
                    w, h = image.size
            except (ImportError, OSError, KeyError) as exc:
                raise ValueError(f"{where}: need Pillow and a packaged texture ({texture}) to verify aspect ratio") from exc
            cols, rows = item.get("columns", 1), item.get("rows", 1)
            if not all(type(v) is int and 0 < v <= 0xffffffff for v in (cols, rows)) or not math.isclose(
                    size[1], size[0] * h * cols / (w * rows), rel_tol=1e-4):
                raise ValueError(f"{where}: dimensions differ from frame aspect ratio; specify a scalar width")
            item[key] = size[0]
            changes.append(f"{where}: {size} -> {size[0]}")


def inspect_lua_package(source: Path, player: str, visit_scene, modules=None):
    """Read and validate the actual payload once, without extracting paths."""
    try:
        manifest, entries, payload = read_package(source)
    except SystemExit as exc:
        raise ValueError(str(exc)) from exc
    meta = _object(manifest, "manifest")
    index = {}
    for name, offset, stored, raw, crc, method in entries:
        if name.lower().endswith((".jks", ".keystore", ".p12", ".pfx", ".mobileprovision", ".p8")):
            raise ValueError("Keep signing files outside the game package")
        if (name in index or any(p in ("", ".", "..") for p in name.split("/"))
                or any(c in name for c in ("\\", ":", "\0"))):
            raise ValueError(f"Invalid or duplicate package path: {name!r}")
        if method not in (0, 1) or offset + stored > len(payload):
            raise ValueError(f"{name}: invalid package entry")
        index[name] = (offset, stored, raw, crc, method)

    def read(name):
        offset, stored, raw, crc, method = index[name]
        data = payload[offset:offset + stored]
        if method:
            try:
                decoder = zlib.decompressobj()
                data = decoder.decompress(data, raw + 1)
                if not decoder.eof:
                    raise ValueError(f"{name}: incomplete or oversized compressed entry")
            except zlib.error as exc:
                raise ValueError(f"{name}: invalid compressed entry") from exc
        if len(data) != raw or zlib.crc32(data) != crc:
            raise ValueError(f"{name}: CRC / size mismatch")
        return data

    if not index:
        raise ValueError("Genesis package is empty")
    project = _object(read("genesis.project.json"), "genesis.project.json") if "genesis.project.json" in index else {}
    scripts = {Path(n).suffix.lower() for n in index if n.startswith("scripts/")}
    if (any(str(doc.get("script_language", "")).lower() in ("js", "javascript") for doc in (meta, project))
            or scripts.intersection({".js", ".mjs"}) and ".lua" not in scripts):
        raise ValueError(f"The {player} Player has Lua enabled and no V8 runtime")

    scene_name = ""
    if meta.get("format") == BUILTIN_GAME_FORMAT:
        assets = {name: read(name) for name in index}
        if modules and modules.mode == "auto":
            modules.required["builtin"] = "genesis.builtin_game"
            for name, data in assets.items():
                modules.observe(name, data)
        errors = validate_builtin_game(meta, assets)
        if errors:
            raise ValueError("; ".join(errors))
    else:
        entry = meta.get("scene", meta.get("entry_scene"))
        if not entry and str(meta.get("entry", "")).endswith(".scene.json"):
            entry = meta["entry"]
        if not entry:
            entry = next((n for n in index if n.startswith("scenes/") and n.endswith(".scene.json")), None)
        if not isinstance(entry, str) or entry not in index:
            raise ValueError(f"Missing package entry scene: {entry}")
        for name in index:
            data = read(name)
            if modules and modules.mode == "auto":
                modules.observe(name, data)
            if name != entry and not name.endswith(".scene.json"):
                continue
            scene = _object(data, name)
            if name == entry:
                scene_name = scene.get("name", "")
            visit_scene(scene, name, read)
    return meta, project, scene_name, index, read


def prepare_package(source: Path, destination: Path, modules=None, *, splat_lod=None):
    """Write only a migrated, private copy if needed."""
    changes, updated, videos = [], {}, {}
    splats = set()

    def migrate(scene, name, read):
        count = len(changes)
        _migrate_scene(scene, name, read, changes, videos)
        if splat_lod is not None:
            collect_splats(scene, name, splats)
        if count != len(changes):
            updated[name] = json.dumps(scene, ensure_ascii=False, allow_nan=False).encode()

    meta, project, scene_name, index, read = inspect_lua_package(source, "native mobile", migrate, modules)
    if splat_lod is not None:
        adapt_splats(index, read, splats, updated, changes, splat_lod)
    if meta.get("format") != BUILTIN_GAME_FORMAT:
        adapt_videos(index, read, videos, updated, changes)
        adapt_formats(index, read, updated, changes)

    if updated:
        if source.resolve() == destination.resolve():
            raise ValueError("Mobile migration cannot overwrite its input")
        records = meta.get("files", [])
        for record in records if isinstance(records, list) else []:
            if isinstance(record, dict) and isinstance(record.get("path"), str) and record["path"] in updated:
                record["size"] = len(updated[record["path"]])
        with contextlib.redirect_stdout(sys.stderr):
            write_package(destination, meta, ((n, updated[n] if n in updated else read(n)) for n in index))
    title = scene_name or meta.get("name") or source.stem
    # Keep the ID stable across rebuilds, output directories and CLI display-name overrides.
    identity = project.get("storage_namespace") or meta.get("game") or f"{meta.get('name')}:{title}"
    suffix = hashlib.sha256(str(identity).encode()).hexdigest()[:16]
    return (destination if updated else source), str(title), "org.genesis.g" + suffix, changes
