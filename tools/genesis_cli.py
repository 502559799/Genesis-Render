#!/usr/bin/env python3
"""
Genesis Render - Offline Game Project CLI & Seed Debug Protocol Validator

Commands:
  export-api  Export authoritative RTTI api_schema.json + LuaLS genesis.d.lua
  init        Scaffold a minimal verified M0 Genesis game project
  validate    Proactive cross-file consistency check (manifest, scenes, assets,
              require() graph, and reflected Lua API symbol verification)
"""

import argparse
import graphlib
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple

if __package__:
    from . import game_catalog
else:
    import game_catalog


REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_PLAYER = REPO_ROOT / "build" / "bin" / "genesis_player"
DEFAULT_WEB_RUNTIME_DIR = REPO_ROOT / "build-web" / "bin"


def find_player_binary() -> Optional[Path]:
    for cand in (DEFAULT_PLAYER, REPO_ROOT / "build" / "genesis_player"):
        if cand.is_file():
            return cand
    return None


def validate_project(target: Path) -> Dict:
    """Programmatic wrapper around `genesis_cli validate --json` for Bench / MCP callers."""
    proc = subprocess.run(
        [sys.executable, str(Path(__file__).resolve()), "validate", str(target), "--json"],
        capture_output=True,
        text=True,
    )
    out = (proc.stdout or "").strip()
    if out:
        try:
            return json.loads(out)
        except json.JSONDecodeError:
            pass
    return {
        "ok": False,
        "target": str(target),
        "errors": [proc.stderr.strip() or proc.stdout.strip() or f"validate exited {proc.returncode}"],
        "warnings": [],
    }

KNOWN_ARCHETYPES = {
    "custom",
    *game_catalog.TEMPLATES,
    "3d_character_action",
    "vision_audio_interactive",
}

LUA_TYPE_MAP = {
    "nil": "nil",
    "bool": "boolean",
    "int": "integer",
    "float": "number",
    "string": "string",
    "vec2": "Vec2",
    "vec3": "Vec3",
    "vec4": "Vec4",
    "quat": "Quat",
    "color": "Color",
    "mat4": "Mat4",
    "object": "any",
    "list": "table",
}

TS_TYPE_MAP = {
    "nil": "null",
    "bool": "boolean",
    "int": "number",
    "float": "number",
    "string": "string",
    "vec2": "Vec2",
    "vec3": "Vec3",
    "vec4": "Vec4",
    "quat": "Quat",
    "color": "Color",
    "mat4": "Mat4",
    "object": "any",
    "list": "any[]",
}


def load_api_schema(player_bin: Optional[Path], schema_path: Optional[Path]) -> Dict:
    if schema_path and schema_path.is_file():
        return json.loads(schema_path.read_text(encoding="utf-8"))
    if player_bin and player_bin.is_file():
        proc = subprocess.run(
            [str(player_bin), "--dump-api-schema"],
            capture_output=True,
            text=True,
            check=True,
        )
        return json.loads(proc.stdout)
    raise FileNotFoundError(
        f"Cannot obtain API schema: neither --schema nor player binary ({player_bin}) exists."
    )


def generate_lua_stubs(schema: Dict) -> str:
    lines: List[str] = [
        "---@meta",
        "-- Auto-generated from Genesis-Render RTTI Registry via `genesis_player --dump-api-schema`.",
        "-- Do not hand-edit; regenerate with `python3 tools/genesis_cli.py export-api`.",
        "",
        "---@class Vec2\n---@field x number\n---@field y number\nlocal Vec2 = {}",
        "---@class Vec3\n---@field x number\n---@field y number\n---@field z number\nlocal Vec3 = {}",
        "---@class Vec4\n---@field x number\n---@field y number\n---@field z number\n---@field w number\nlocal Vec4 = {}",
        "---@class Color\n---@field r number\n---@field g number\n---@field b number\n---@field a number\nlocal Color = {}",
        "---@class Quat\n---@field x number\n---@field y number\n---@field z number\n---@field w number\nlocal Quat = {}",
        "---@class Mat4\nlocal Mat4 = {}",
        "",
    ]

    for tname, tinfo in sorted(schema.get("types", {}).items()):
        desc = tinfo.get("description", "")
        if desc:
            lines.append(f"--- {desc}")
        lines.append(f"---@class {tname}")
        for prop in tinfo.get("properties", []):
            ltype = prop.get("object_type") or LUA_TYPE_MAP.get(prop.get("type", "any"), "any")
            ro = " (readonly)" if prop.get("readonly") else ""
            pdesc = prop.get("description", "")
            lines.append(f"---@field {prop['name']} {ltype} {pdesc}{ro}".rstrip())
        lines.append(f"{tname} = {{}}")
        if "constructor" in tinfo:
            lines.append(f"--- {tinfo.get('constructor', '')}")
            lines.append(f"---@return {tname}")
            lines.append(f"function {tname}.new(...) end")
        for m in tinfo.get("methods", []):
            sig = m.get("signature", "")
            mdesc = m.get("description", "")
            if sig or mdesc:
                lines.append(f"--- {sig} {mdesc}".strip())
            lines.append(f"function {tname}:{m['name']}(...) end")
        lines.append("")

    for gname, gtype in sorted(schema.get("globals", {}).items()):
        lines.append(f"---@type {gtype}")
        lines.append(f"{gname} = nil")
    lines.append("")

    for fn in schema.get("builtin_functions", []) + schema.get("functions", []):
        sig = fn.get("signature", "")
        fdesc = fn.get("description", "")
        lines.append(f"--- {sig} {fdesc}".strip())
        lines.append(f"function {fn['name']}(...) end")
    lines.append("")
    return "\n".join(lines)


def generate_ts_stubs(schema: Dict) -> str:
    lines: List[str] = [
        "// Auto-generated from Genesis-Render RTTI Registry via `genesis_player --dump-api-schema`.",
        "// Do not hand-edit; regenerate with `python3 tools/genesis_cli.py export-api`.",
        "",
        "interface Vec2 { x: number; y: number; length(): number; dot(other: Vec2): number; }",
        "interface Vec3 { x: number; y: number; z: number; length(): number; normalized(): Vec3; dot(other: Vec3): number; cross(other: Vec3): Vec3; lerp(other: Vec3, t: number): Vec3; }",
        "interface Vec4 { x: number; y: number; z: number; w: number; }",
        "interface Color { r: number; g: number; b: number; a: number; }",
        "interface Quat { x: number; y: number; z: number; w: number; }",
        "type Mat4 = number[];",
        "",
    ]
    for tname, tinfo in sorted(schema.get("types", {}).items()):
        desc = tinfo.get("description", "")
        if desc:
            lines.append(f"/** {desc} */")
        lines.append(f"interface {tname} {{")
        for prop in tinfo.get("properties", []):
            tstype = prop.get("object_type") or TS_TYPE_MAP.get(prop.get("type", "any"), "any")
            ro = "readonly " if prop.get("readonly") else ""
            pdesc = prop.get("description", "")
            if pdesc:
                lines.append(f"  /** {pdesc} */")
            lines.append(f"  {ro}{prop['name']}: {tstype};")
        for m in tinfo.get("methods", []):
            sig = m.get("signature", "")
            mdesc = m.get("description", "")
            doc = f"{sig} {mdesc}".strip()
            if doc:
                lines.append(f"  /** {doc} */")
            lines.append(f"  {m['name']}(...args: any[]): any;")
        lines.append("}")
        if "constructor" in tinfo:
            lines.append(f"declare const {tname}: {{ new(...args: any[]): {tname}; }};")
        lines.append("")

    for gname, gtype in sorted(schema.get("globals", {}).items()):
        lines.append(f"declare const {gname}: {gtype};")
    lines.append("")
    for fn in schema.get("builtin_functions", []) + schema.get("functions", []):
        doc = f"{fn.get('signature', '')} {fn.get('description', '')}".strip()
        if doc:
            lines.append(f"/** {doc} */")
        lines.append(f"declare function {fn['name']}(...args: any[]): any;")
    lines.append("")
    return "\n".join(lines)


def cmd_export_api(args: argparse.Namespace) -> int:
    player = Path(args.player)
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    schema = load_api_schema(player, None)
    schema_file = out_dir / "api_schema.json"
    lua_file = out_dir / "genesis.d.lua"
    ts_file = out_dir / "genesis.d.ts"
    schema_file.write_text(json.dumps(schema, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    lua_file.write_text(generate_lua_stubs(schema), encoding="utf-8")
    ts_file.write_text(generate_ts_stubs(schema), encoding="utf-8")
    print(
        f"Exported {len(schema.get('types', {}))} reflected types -> {schema_file}, {lua_file}, and {ts_file}"
    )
    return 0


def resolve_asset(asset_root: Path, rel: str) -> Path:
    p = Path(rel.removeprefix("res://"))
    if p.is_absolute():
        return p
    return (asset_root / p).resolve()


_SPRITES = ("sprite", "frame_animation", "sequence_frame", "sprite_animation",
            "sequence_frame_animation", "sequence", "sequence_animation")
_VIDEOS = ("video", "video_player")


def scene_media(components):
    """Match selectMedia in scene_loader, including first-alias precedence."""
    for aliases in (_SPRITES, _VIDEOS):
        for name in aliases:
            item = components.get(name)
            if isinstance(item, dict):
                yield name, item
                break
            if isinstance(item, str) and name in (*_VIDEOS, "sequence", "sequence_animation"):
                yield name, {"path": item}
                break


def validate_multiplayer_fields(scene_doc, scene_name, errors):
    ids = set()
    for index, entity in enumerate(scene_doc["entities"]):
        components = entity.get("components") if isinstance(entity, dict) else None
        if not isinstance(components, dict) or "multiplayer_sync" not in components:
            continue
        prefix = f"[SCENE_SCHEMA] {scene_name} entities[{index}] components.multiplayer_sync"
        sync = components["multiplayer_sync"]
        if not isinstance(sync, dict):
            errors.append(prefix + " must be an object")
            continue
        uid = sync.get("network_id")
        if type(uid) is not int or not 1 <= uid <= 65535 or uid in ids:
            errors.append(prefix + ".network_id must be a unique integer in 1..65535")
        else:
            ids.add(uid)
        smooth = sync.get("smooth_ms", 40)
        if type(smooth) not in (int, float) or not 0 <= smooth <= 500:
            errors.append(prefix + ".smooth_ms must be a number in 0..500")
    if len(ids) > 32:
        errors.append(f"[SCENE_SCHEMA] {scene_name} supports at most 32 MultiplayerSync objects")


def validate_media_fields(scene_doc, scene_name, errors):
    def number(x):
        return type(x) in (float, int) and abs(x) <= 3.4028234663852886e38

    for index, entity in enumerate(scene_doc["entities"]):
        if not isinstance(entity, dict) or not isinstance(entity.get("components"), dict):
            continue
        for name, item in scene_media(entity["components"]):
            prefix = (f"[SCENE_SCHEMA] {scene_name} entities[{index}] "
                      f"({entity.get('name', 'Entity')}) components.{name}.")
            field = "size" if "size" in item else "width"
            if field in item and not number(item[field]):
                errors.append(prefix + field + ": expected a single numeric width, not [width, height]; "
                              "height follows the frame aspect ratio.")
            if "screen_position" in item:
                pos = item["screen_position"]
                if not (isinstance(pos, list) and len(pos) in (2, 3) and all(map(number, pos))):
                    errors.append(prefix + "screen_position: expected top-left [x,y] or [x,y,z].")


def validate_gaussian_fields(scene_doc, scene_name, errors):
    for index, entity in enumerate(scene_doc["entities"]):
        comps = entity.get("components") if isinstance(entity, dict) else None
        if not isinstance(comps, dict):
            continue
        name = "gaussian_splat" if "gaussian_splat" in comps else "gaussian"
        if name not in comps:
            continue
        prefix = f"[SCENE_SCHEMA] {scene_name} entities[{index}] components.{name}"
        cloud = comps[name]
        if not isinstance(cloud, dict):
            errors.append(prefix + " must be an object")
            continue
        path = cloud.get("path", cloud.get("source_path"))
        if not isinstance(path, str) or Path(path).suffix.lower() not in (".ply", ".splat", ".spz"):
            errors.append(prefix + ".path must reference a PLY, SPLAT or SPZ file")
        limit = cloud.get("max_splats", 0)
        if type(limit) is not int or not 0 <= limit <= 4294967295:
            errors.append(prefix + ".max_splats must be an integer in 0..4294967295")
        distance = cloud.get("lod_distance", 0)
        if type(distance) not in (int, float) or not 0 <= distance <= 1e6:
            errors.append(prefix + ".lod_distance must be a number in 0..1000000")
        sigma = cloud.get("large_splat_sigma", 3.33)
        if type(sigma) not in (int, float) or not 1.5 <= sigma <= 3.33:
            errors.append(prefix + ".large_splat_sigma must be a number in 1.5..3.33")


def collect_scene_asset_refs(scene_doc: Dict) -> List[Tuple[str, str]]:
    """Returns list of (category, relative_path) referenced by a Schema v2 .scene.json."""
    refs: List[Tuple[str, str]] = []
    render = scene_doc.get("render")
    graph = render.get("pipeline_graph") if isinstance(render, dict) else None
    if isinstance(graph, dict) and isinstance(graph.get("nodes"), list):
        for node in graph["nodes"]:
            if isinstance(node, dict) and node.get("type") == "gaussian_splats":
                asset = node.get("asset")
                if isinstance(asset, str) and asset:
                    refs.append(("pipeline_graph.gaussian_splats.asset", asset))
    aud = scene_doc.get("audio")
    if isinstance(aud, dict):
        bl = aud.get("bus_layout")
        if isinstance(bl, str) and bl and not bl.startswith(("builtin:", "rt:", "ext://")):
            refs.append(("audio.bus_layout", bl))
    for mat in scene_doc.get("materials", []):
        if not isinstance(mat, dict):
            continue
        tex_map = mat.get("textures", {})
        if isinstance(tex_map, dict):
            for slot, val in tex_map.items():
                if isinstance(val, str) and val and not val.startswith("builtin:"):
                    refs.append((f"material.texture.{slot}", val))
        for slot in ("albedo", "base_color", "normal", "metallic_roughness", "occlusion", "emissive"):
            val = mat.get(slot)
            if isinstance(val, str) and val and not val.startswith("builtin:"):
                refs.append((f"material.{slot}", val))

    for ent in scene_doc.get("entities", []):
        if not isinstance(ent, dict):
            continue
        if isinstance(ent.get("model"), str) and ent["model"]:
            refs.append(("entity.model", ent["model"]))
        mesh = ent.get("mesh")
        if isinstance(mesh, dict) and isinstance(mesh.get("model"), str) and mesh["model"]:
            refs.append(("entity.mesh.model", mesh["model"]))
        if isinstance(ent.get("script"), str) and ent["script"]:
            refs.append(("entity.script", ent["script"]))
        comps = ent.get("components", {})
        if not isinstance(comps, dict):
            continue
        prefab = ent.get("prefab", comps.get("prefab"))
        if isinstance(prefab, dict) and isinstance(prefab.get("source"), str):
            refs.append(("entity.prefab", prefab["source"]))
        widgets = [comps.get("ui_widget")]
        overrides = prefab.get("overrides") if isinstance(prefab, dict) else None
        if isinstance(overrides, dict):
            for member in overrides.values():
                if isinstance(member, dict):
                    widgets.append(member.get("ui_widget"))
                    if isinstance(member.get("components"), dict):
                        widgets.append(member["components"].get("ui_widget"))
        for widget in widgets:
            texture = widget.get("texture") if isinstance(widget, dict) else None
            if isinstance(texture, str) and texture and not texture.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.ui_widget.texture", texture))
        if isinstance(comps.get("mesh"), dict) and isinstance(comps["mesh"].get("model"), str):
            refs.append(("components.mesh.model", comps["mesh"]["model"]))
        env = comps.get("environment")
        if isinstance(env, dict) and isinstance(env.get("hdr"), str) and env["hdr"]:
            refs.append(("components.environment.hdr", env["hdr"]))
        cloud = comps.get("gaussian_splat", comps.get("gaussian"))
        if isinstance(cloud, dict):
            path = cloud.get("path", cloud.get("source_path"))
            if isinstance(path, str) and path:
                refs.append(("components.gaussian_splat.path", path))
        sc = comps.get("script")
        if isinstance(sc, dict) and isinstance(sc.get("path"), str) and sc["path"]:
            refs.append(("components.script.path", sc["path"]))
        for name, item in scene_media(comps):
            if name in _VIDEOS:
                keys = (("path", "video", "video_path", "source", "file"), ("poster",))
            else:
                sequence = ("sequence", "sequence_animation", "frames")
                if name in ("sequence", "sequence_animation"):
                    sequence += ("path",)
                keys = (("texture", "atlas"), sequence)
            for group in keys:
                key = next((k for k in group if isinstance(item.get(k), str)), None)
                if key and item[key] and not item[key].startswith(("builtin:", "rt:", "ext://")):
                    refs.append((f"components.{name}.{key}", item[key]))
        for ap_key in ("audio_player", "audio_player_2d", "audio_player_3d"):
            ap = comps.get(ap_key)
            if isinstance(ap, dict) and isinstance(ap.get("stream"), str) and ap["stream"]:
                refs.append((f"components.{ap_key}.stream", ap["stream"]))
        pe = comps.get("particle_emitter", comps.get("particles", comps.get("particle")))
        if isinstance(pe, dict):
            tex = pe.get("texture")
            if isinstance(tex, str) and tex and not tex.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.particle_emitter.texture", tex))
            vfx_ref = pe.get("vfx_asset")
            if isinstance(vfx_ref, str) and vfx_ref and not vfx_ref.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.particle_emitter.vfx_asset", vfx_ref))
        tr = comps.get("trail_renderer", comps.get("trail"))
        if isinstance(tr, dict):
            tex = tr.get("texture")
            if isinstance(tex, str) and tex and not tex.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.trail_renderer.texture", tex))
        at = comps.get("animation_tree")
        if isinstance(at, dict):
            gref = at.get("graph")
            if isinstance(gref, str) and gref and not gref.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.animation_tree.graph", gref))
        ap = comps.get("animation_player")
        if isinstance(ap, dict) and isinstance(ap.get("clips"), list):
            for cref in ap["clips"]:
                if isinstance(cref, str) and cref and not cref.startswith(("builtin:", "rt:", "ext://")):
                    refs.append(("components.animation_player.clips", cref))
        bt = comps.get("behavior_tree")
        if isinstance(bt, dict):
            tref = bt.get("tree")
            if isinstance(tref, str) and tref and not tref.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.behavior_tree.tree", tref))
        nm = comps.get("nav_mesh")
        if isinstance(nm, dict):
            nref = nm.get("navmesh_asset")
            if isinstance(nref, str) and nref and not nref.startswith(("builtin:", "rt:", "ext://")):
                refs.append(("components.nav_mesh.navmesh_asset", nref))
    return refs


_LUA_NON_CODE = re.compile(
    r"(?:--)?\[(=*)\[.*?(?:\]\1\]|\Z)|--[^\n]*"
    r'''|"(?:\\.|[^"\\])*(?:"|\Z)|'(?:\\.|[^'\\])*(?:'|\Z)''', re.DOTALL)


def lua_literals(src: str):
    """Yield literal strings and whether they are direct require arguments, excluding comments."""
    previous = 0
    for token in _LUA_NON_CODE.finditer(src):
        value = token[0]
        if not value.startswith("--"):
            pad = len(token[1]) + 2 if token[1] is not None else 1
            module = re.search(r"\brequire\s*\(?\s*$", src[previous:token.start()]) is not None
            yield value[pad:-pad], module
        previous = token.end()


def strip_lua_comments_and_strings(src: str) -> str:
    # Scan once so a "--" inside a string cannot hide real code. Preserve both
    # line numbers and offsets for diagnostics and Studio's targeted repairs.
    return _LUA_NON_CODE.sub(lambda match: re.sub(r"[^\n]", " ", match[0]), src)


def strip_js_comments_and_strings(src: str) -> str:
    out = re.sub(r"/\*[\s\S]*?\*/", " ", src)
    out = re.sub(r"//[^\n]*", "", out)
    out = re.sub(r'"(?:\\.|[^"\\])*"', '""', out)
    out = re.sub(r"'(?:\\.|[^'\\])*'", "''", out)
    out = re.sub(r"`(?:\\.|[^`\\])*`", "``", out)
    return out


def validate_script_file(
    script_path: Path,
    asset_root: Path,
    schema: Optional[Dict],
    errors: List[str],
    warnings: List[str],
) -> None:
    is_js = script_path.suffix.lower() == ".js"
    ext = ".js" if is_js else ".lua"
    try:
        raw = script_path.read_text(encoding="utf-8")
    except Exception as exc:
        errors.append(f"[SCRIPT_READ] {script_path}: {exc}")
        return

    # 1. Check require("...") module paths exist under asset_root/scripts/ or asset_root/
    for m in re.finditer(r"""\brequire\s*\(\s*["']([^"']+)["']\s*\)""", raw):
        mod = m.group(1)
        norm = mod
        if is_js:
            while norm.startswith("./"):
                norm = norm[2:]
        if norm.endswith(ext):
            norm = norm[: -len(ext)]
        if norm.startswith("/") or ".." in norm.split("/") or ".." in norm.split("."):
            errors.append(f"[REQUIRE_UNSAFE] {script_path}: unsafe require path '{mod}'")
            continue
        rel = norm.replace(".", "/") + ext
        if not (asset_root / "scripts" / rel).is_file() and not (asset_root / rel).is_file():
            errors.append(
                f"[REQUIRE_MISSING] {script_path}: require('{mod}') not found under {asset_root / 'scripts'}"
            )

    # 2. Check reflected global member accesses against authoritative API schema
    if schema:
        globals_map: Dict[str, str] = schema.get("globals", {})
        types_map: Dict[str, Dict] = schema.get("types", {})
        valid_members: Dict[str, Set[str]] = {}
        for tname, tinfo in types_map.items():
            members: Set[str] = set()
            for p in tinfo.get("properties", []):
                members.add(p["name"])
            for m_info in tinfo.get("methods", []):
                members.add(m_info["name"])
            if "constructor" in tinfo:
                members.add("new")
            valid_members[tname] = members

        cleaned = strip_js_comments_and_strings(raw) if is_js else strip_lua_comments_and_strings(raw)
        sep_pat = r"(\.)" if is_js else r"([:.])"
        for gname, tname in globals_map.items():
            allowed = valid_members.get(tname, set())
            pattern = re.compile(rf"\b{re.escape(gname)}\s*{sep_pat}\s*([A-Za-z_][A-Za-z0-9_]*)")
            for match in pattern.finditer(cleaned):
                member = match.group(2)
                if member not in allowed:
                    line_no = cleaned[: match.start()].count("\n") + 1
                    errors.append(
                        f"[UNKNOWN_API] {script_path}:{line_no}: '{gname}{match.group(1)}{member}' "
                        f"does not exist on reflected type '{tname}'"
                    )

        # Also check TypeName.new(...) or CommandBuffer:method(...)
        for tname, tinfo in types_map.items():
            if "constructor" not in tinfo:
                continue
            allowed = valid_members.get(tname, set())
            pattern = re.compile(rf"\b{re.escape(tname)}\s*\.\s*([A-Za-z_][A-Za-z0-9_]*)")
            for match in pattern.finditer(cleaned):
                member = match.group(1)
                if member not in allowed:
                    line_no = cleaned[: match.start()].count("\n") + 1
                    errors.append(
                        f"[UNKNOWN_API] {script_path}:{line_no}: '{tname}.{member}' "
                        f"does not exist on reflected type '{tname}'"
                    )

    # 3. Check literal asset references. Do not mistake a computed path prefix for a file.
    for fn_name, pattern in (
        ("drawTexture", r"""\bdrawTexture\s*\(\s*["']([^"']+)["']"""),
        ("game_ui:image", r"""\bgame_ui\s*[:.]\s*image\s*\(\s*["']([^"']+)["']\s*,"""),
        ("game_ui:spriteFrame", r"""\bgame_ui\s*[:.]\s*spriteFrame\s*\(\s*["']([^"']+)["']\s*,"""),
        ("playFile", r"""\bplayFile\s*\(\s*["']([^"']+)["']"""),
        ("loadScene", r"""\bloadScene\s*\(\s*["']([^"']+)["']"""),
    ):
        for m in re.finditer(pattern, raw):
            ref = m.group(1)
            if ref.startswith("builtin:"):
                continue
            resolved = resolve_asset(asset_root, ref)
            fallback = resolve_asset(REPO_ROOT / "assets", ref)
            if not resolved.is_file() and not fallback.is_file():
                warnings.append(
                    f"[SCRIPT_ASSET_MISSING] {script_path}: {fn_name}('{ref}') not found under {asset_root}"
                )


def cmd_validate(args: argparse.Namespace) -> int:
    target = Path(args.target).resolve()
    errors: List[str] = []
    warnings: List[str] = []

    schema: Optional[Dict] = None
    try:
        schema = load_api_schema(
            Path(args.player) if args.player else DEFAULT_PLAYER,
            Path(args.schema) if args.schema else None,
        )
    except Exception as exc:
        warnings.append(f"[SCHEMA_UNAVAILABLE] API symbol check skipped: {exc}")

    scene_files: List[Path] = []
    asset_root = target if target.is_dir() else target.parent

    manifest_path: Optional[Path] = None
    if target.is_dir() and (target / "genesis.project.json").is_file():
        manifest_path = target / "genesis.project.json"
    elif target.is_file() and target.name == "genesis.project.json":
        manifest_path = target

    if manifest_path:
        try:
            mdoc = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[MANIFEST_JSON] {manifest_path}: {exc}")
            mdoc = {}
        if isinstance(mdoc, dict):
            if mdoc.get("schema_version", 1) != 1:
                errors.append(f"[MANIFEST_SCHEMA] unsupported schema_version: {mdoc.get('schema_version')}")
            if not mdoc.get("name"):
                errors.append("[MANIFEST_FIELD] missing non-empty 'name'")
            if not mdoc.get("entry_scene"):
                errors.append("[MANIFEST_FIELD] missing 'entry_scene'")
            lang = mdoc.get("script_language", "lua")
            if lang not in ("lua", "js"):
                errors.append(f"[MANIFEST_FIELD] script_language must be 'lua' or 'js', got '{lang}'")
            arch = mdoc.get("archetype", "custom")
            if arch not in KNOWN_ARCHETYPES:
                warnings.append(f"[MANIFEST_ARCHETYPE] unknown archetype '{arch}'")
            asset_root = (manifest_path.parent / mdoc.get("asset_root", ".")).resolve()
            if not asset_root.is_dir():
                errors.append(f"[ASSET_ROOT] directory does not exist: {asset_root}")
            if mdoc.get("entry_scene"):
                entry = resolve_asset(asset_root, mdoc["entry_scene"])
                if not entry.is_file():
                    errors.append(f"[ENTRY_SCENE_MISSING] {entry}")
                else:
                    scene_files.append(entry)
            for sname, srel in (mdoc.get("scenes") or {}).items():
                sp = resolve_asset(asset_root, srel)
                if not sp.is_file():
                    errors.append(f"[SCENE_MISSING] scene '{sname}' -> {sp}")
                elif sp not in scene_files:
                    scene_files.append(sp)
            if mdoc.get("audio_bus_layout"):
                bus = resolve_asset(asset_root, mdoc["audio_bus_layout"])
                if not bus.is_file():
                    errors.append(f"[AUDIO_BUS_MISSING] {bus}")
    elif target.is_file() and target.name.endswith(".scene.json"):
        scene_files.append(target)
        if args.assets:
            asset_root = Path(args.assets).resolve()
        elif (target.parent.parent / "textures").is_dir() or (target.parent.parent / "models").is_dir():
            asset_root = target.parent.parent
    else:
        errors.append(f"[TARGET_INVALID] expected project directory with genesis.project.json or .scene.json: {target}")

    checked_scripts: Set[Path] = set()
    vfx_files: Set[Path] = set()
    anim_files: Set[Path] = set()
    bt_files: Set[Path] = set()
    bus_files: Set[Path] = set()
    pending = list(scene_files)
    visited = set()
    prefabs = graphlib.TopologicalSorter()
    while pending:
        sf = pending.pop()
        if sf in visited:
            continue
        visited.add(sf)
        try:
            sdoc = json.loads(sf.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[SCENE_JSON] {sf}: {exc}")
            continue
        if not isinstance(sdoc, dict) or not isinstance(sdoc.get("entities"), list):
            errors.append(f"[SCENE_SCHEMA] {sf}: missing 'entities' array")
            continue
        if sf.name.endswith(".prefab.json") and (sdoc.get("prefab_version") != 1 or not sdoc["entities"]):
            errors.append(f"[PREFAB_SCHEMA] {sf.name}: expected prefab_version 1 and a root entity")
            continue
        validate_media_fields(sdoc, sf.name, errors)
        validate_multiplayer_fields(sdoc, sf.name, errors)
        validate_gaussian_fields(sdoc, sf.name, errors)
        for cat, rel in collect_scene_asset_refs(sdoc):
            resolved = resolve_asset(asset_root, rel)
            if not resolved.is_file():
                errors.append(f"[ASSET_MISSING] {sf.name} ({cat}): '{rel}' not found under {asset_root}")
            elif cat == "entity.prefab":
                resolved = resolved.resolve()
                if not resolved.is_relative_to(asset_root) or not resolved.name.endswith(".prefab.json"):
                    errors.append(f"[PREFAB_PATH] {sf.name}: use a .prefab.json under the asset root")
                else:
                    prefabs.add(sf, resolved)
                    pending.append(resolved)
            elif cat == "components.particle_emitter.vfx_asset":
                resolved = resolved.resolve()
                if not resolved.is_relative_to(asset_root) or not resolved.name.endswith(".vfx.json"):
                    errors.append(f"[VFX_PATH] {sf.name}: use a .vfx.json under the asset root")
                else:
                    vfx_files.add(resolved)
            elif cat == "components.animation_tree.graph":
                resolved = resolved.resolve()
                if not resolved.is_relative_to(asset_root) or not resolved.name.endswith(".animgraph.json"):
                    errors.append(f"[ANIM_PATH] {sf.name}: use a .animgraph.json under the asset root")
                else:
                    anim_files.add(resolved)
            elif cat == "components.behavior_tree.tree":
                resolved = resolved.resolve()
                if not resolved.is_relative_to(asset_root) or not resolved.name.endswith(".bt.json"):
                    errors.append(f"[BT_PATH] {sf.name}: use a .bt.json under the asset root")
                else:
                    bt_files.add(resolved)
            elif cat == "audio.bus_layout":
                resolved = resolved.resolve()
                if not resolved.is_relative_to(asset_root) or not (resolved.name.endswith(".bus.json") or "bus_layout" in resolved.name):
                    errors.append(f"[AUDIO_BUS_PATH] {sf.name}: use an audio/*.bus.json under the asset root")
                else:
                    bus_files.add(resolved)
            elif cat.endswith("script") or cat.endswith("script.path"):
                if resolved.suffix.lower() in (".lua", ".js"):
                    checked_scripts.add(resolved)

    # A shared template may be visited repeatedly. Only cycles and excessive
    # nesting fail the engine's prefab loader.
    try:
        prefabs.prepare()
    except graphlib.CycleError as exc:
        errors.append("[PREFAB_CYCLE] " + " -> ".join(path.name for path in exc.args[1]))
    else:
        depth = 0
        while prefabs.is_active():
            batch = prefabs.get_ready()
            if depth >= 16:
                errors.append(f"[PREFAB_DEPTH] {batch[0].name}: nesting must be below 16")
                break
            prefabs.done(*batch)
            depth += 1

    vfx_dir = asset_root / "vfx"
    if vfx_dir.is_dir():
        for vp in sorted(vfx_dir.rglob("*.vfx.json")):
            vfx_files.add(vp.resolve())

    for vp in sorted(vfx_files):
        try:
            vdoc = json.loads(vp.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[VFX_JSON] {vp.name}: {exc}")
            continue
        if not isinstance(vdoc, dict):
            errors.append(f"[VFX_SCHEMA] {vp.name}: expected JSON object")
            continue
        if "vfx_version" in vdoc:
            layers = vdoc.get("layers")
            if vdoc.get("vfx_version") != 1 or not isinstance(layers, list) or not layers:
                errors.append(f"[VFX_SCHEMA] {vp.name}: expected vfx_version 1 and non-empty 'layers' array")
                continue
            for layer in layers:
                if not isinstance(layer, dict):
                    errors.append(f"[VFX_SCHEMA] {vp.name}: layer must be an object")
                    continue
                for comp_key in ("particle_emitter", "trail_renderer"):
                    comp = layer.get(comp_key)
                    tex = comp.get("texture") if isinstance(comp, dict) else None
                    if isinstance(tex, str) and tex and not tex.startswith(("builtin:", "rt:", "ext://")):
                        if not resolve_asset(asset_root, tex).is_file():
                            errors.append(f"[ASSET_MISSING] {vp.name} ({comp_key}.texture): '{tex}' not found under {asset_root}")
        elif vdoc.get("version") == 1:
            tex = vdoc.get("texture")
            if isinstance(tex, str) and tex and not tex.startswith(("builtin:", "rt:", "ext://")):
                if not resolve_asset(asset_root, tex).is_file():
                    errors.append(f"[ASSET_MISSING] {vp.name} (texture): '{tex}' not found under {asset_root}")
        else:
            errors.append(f"[VFX_SCHEMA] {vp.name}: expected vfx_version 1 or emitter version 1")

    anim_dir = asset_root / "animations"
    if anim_dir.is_dir():
        for ap in sorted(anim_dir.rglob("*.animgraph.json")):
            anim_files.add(ap.resolve())

    valid_anim_nodes = {"clip", "blend2", "add2", "blend_space_1d", "blend_space_2d", "state_machine"}
    for ap in sorted(anim_files):
        try:
            adoc = json.loads(ap.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[ANIM_JSON] {ap.name}: {exc}")
            continue
        if (not isinstance(adoc, dict) or adoc.get("version") != 1 or
                adoc.get("kind") != "Genesis.AnimationTree" or not isinstance(adoc.get("root"), dict)):
            errors.append(f"[ANIM_SCHEMA] {ap.name}: expected version 1, kind 'Genesis.AnimationTree' and root object")
            continue
        rtype = adoc["root"].get("type")
        if rtype not in valid_anim_nodes:
            errors.append(f"[ANIM_SCHEMA] {ap.name}: unknown root node type '{rtype}'")

    ai_dir = asset_root / "ai"
    if ai_dir.is_dir():
        for bp in sorted(ai_dir.rglob("*.bt.json")):
            bt_files.add(bp.resolve())

    valid_bt_nodes = {
        "sequence", "selector", "parallel",
        "inverter", "repeater", "cooldown", "timeout", "succeeder",
        "bb_check", "check_target_in_range", "check_arrived",
        "wait", "move_to", "patrol", "set_bb",
        "anim_trigger", "anim_set_float", "anim_set_bool", "lua_callback",
    }
    for bp in sorted(bt_files):
        try:
            bdoc = json.loads(bp.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[BT_JSON] {bp.name}: {exc}")
            continue
        if (not isinstance(bdoc, dict) or bdoc.get("version") != 1 or
                bdoc.get("kind") != "Genesis.BehaviorTree" or not isinstance(bdoc.get("root"), dict)):
            errors.append(f"[BT_SCHEMA] {bp.name}: expected version 1, kind 'Genesis.BehaviorTree' and root object")
            continue
        rtype = bdoc["root"].get("type")
        if rtype not in valid_bt_nodes:
            errors.append(f"[BT_SCHEMA] {bp.name}: unknown root node type '{rtype}'")

    audio_dir = asset_root / "audio"
    if audio_dir.is_dir():
        for ap in sorted(audio_dir.rglob("*.bus.json")):
            bus_files.add(ap.resolve())
    for ap in sorted(bus_files):
        try:
            adoc = json.loads(ap.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[AUDIO_BUS_JSON] {ap.name}: {exc}")
            continue
        if not isinstance(adoc, dict) or not isinstance(adoc.get("buses"), list) or len(adoc["buses"]) == 0:
            errors.append(f"[AUDIO_BUS_SCHEMA] {ap.name}: expected object with non-empty 'buses' array")
            continue
        if not any(isinstance(b, dict) and b.get("name") == "Master" for b in adoc["buses"]):
            errors.append(f"[AUDIO_BUS_SCHEMA] {ap.name}: bus layout must include a 'Master' bus")

    # Also validate all .lua and .js scripts under asset_root/scripts/
    scripts_dir = asset_root / "scripts"
    if scripts_dir.is_dir():
        for lp in sorted(scripts_dir.rglob("*.lua")):
            checked_scripts.add(lp.resolve())
        for jp in sorted(scripts_dir.rglob("*.js")):
            checked_scripts.add(jp.resolve())

    for lp in sorted(checked_scripts):
        validate_script_file(lp, asset_root, schema, errors, warnings)

    ok = len(errors) == 0
    report = {
        "ok": ok,
        "target": str(target),
        "asset_root": str(asset_root),
        "scenes_checked": len(scene_files),
        "scripts_checked": len(checked_scripts),
        "errors": errors,
        "warnings": warnings,
    }
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        status = "PASS" if ok else "FAIL"
        print(
            f"[genesis_cli validate] {status} (scenes={len(scene_files)}, "
            f"scripts={len(checked_scripts)}, errors={len(errors)}, warnings={len(warnings)})"
        )
        for w in warnings:
            print(f"  WARN : {w}")
        for e in errors:
            print(f"  ERROR: {e}")
    return 0 if ok else 1


def cmd_templates(args: argparse.Namespace) -> int:
    if args.json:
        print(json.dumps(game_catalog.CATALOG, ensure_ascii=False, indent=2))
    else:
        for entry in game_catalog.TEMPLATES.values():
            print(f'{entry["id"]:20} {entry["title"]}  /  {entry["controls"]}')
            print(" " * 21 + "Modules: " + ", ".join(entry["modules"]))
    return 0


def cmd_init(args: argparse.Namespace) -> int:
    proj_dir = Path(args.dir).resolve()
    lang, archetype = args.lang, args.archetype
    extras = getattr(args, "module", [])
    if lang == "js" and (extras or archetype in ("2d_reflex", "2d_memory")):
        print("Gameplay modules and pad templates require --lang lua.", file=sys.stderr)
        return 1
    template = archetype if archetype in game_catalog.TEMPLATES else "3d_physics_arcade"
    try:
        modules = list(dict.fromkeys(game_catalog.TEMPLATES[template]["modules"] + game_catalog.selected(extras)))
    except ValueError as error:
        print(error, file=sys.stderr)
        return 1
    if lang == "lua":
        for name in modules:
            dest = proj_dir / "scripts/lib" / (name + ".lua")
            if dest.is_symlink() or dest.exists() or dest.parent.is_symlink() or dest.parent.parent.is_symlink():
                print(f"Cannot overwrite an existing module: {dest}", file=sys.stderr)
                return 1
    (proj_dir / "scenes").mkdir(parents=True, exist_ok=True)
    (proj_dir / "scripts" / "lib").mkdir(parents=True, exist_ok=True)
    script_rel = "scripts/main.js" if lang == "js" else "scripts/main.lua"

    manifest = {
        "schema_version": 1,
        "name": args.name,
        "version": "0.1.0",
        "archetype": archetype,
        "entry_scene": "scenes/main.scene.json",
        "scenes": {"main": "scenes/main.scene.json"},
        "asset_root": ".",
        "script_language": lang,
        "storage_namespace": re.sub(r"[^a-z0-9_]+", "_", args.name.lower()).strip("_") or "game",
        "window": {"width": 640, "height": 360, "title": args.name},
        "input_actions": {
            "action": ["space", "enter"],
            "left": ["a", "left"],
            "right": ["d", "right"],
            "restart": ["r"],
        },
        "playtest": {"fixed_dt": 1.0 / 60.0, "seed": 42},
    }
    (proj_dir / "genesis.project.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )

    is_2d = template.startswith("2d_")
    if is_2d:
        scene = {
            "name": args.name,
            "render": {
                "tonemap": "aces",
                "exposure": 1.0,
                "skybox": False,
                "ibl": False,
                "sky_tint": [0.05, 0.07, 0.12, 1.0],
                "ground_tint": [0.04, 0.05, 0.09, 1.0],
            },
            "entities": [
                {
                    "name": "MainCamera",
                    "transform": {"position": [0, 0, 5]},
                    "components": {"camera": {"fov": 50, "near": 0.1, "far": 100}},
                },
                {
                    "name": "GameController",
                    "transform": {"position": [0, 0, 0]},
                    "components": {"script": {"path": script_rel, "language": lang}},
                },
            ],
        }
    else:
        scene = {
            "name": args.name,
            "render": {
                "tonemap": "aces",
                "exposure": 1.1,
                "skybox": True,
                "ibl": True,
            },
            "entities": [
                {
                    "name": "MainCamera",
                    "transform": {"position": [0, 2.2, 6.0], "euler": [-15, 0, 0]},
                    "components": {"camera": {"fov": 50, "near": 0.1, "far": 200}},
                },
                {
                    "name": "Sun",
                    "transform": {"euler": [-45, -35, 0]},
                    "components": {"light": {"type": "directional", "color": [1.0, 0.97, 0.92], "intensity": 4.5}},
                },
                {
                    "name": "Hero",
                    "transform": {"position": [0, 0.5, 0]},
                    "mesh": {"kind": "box", "size": 1.0},
                    "components": {
                        "script": {"path": script_rel, "language": lang},
                    },
                },
            ],
        }
    (proj_dir / "scenes" / "main.scene.json").write_text(
        json.dumps(scene, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )

    if lang == "js":
        helper_js = """exports.clamp = function (v, lo, hi) {
    return Math.max(lo, Math.min(hi, v));
};
"""
        (proj_dir / "scripts" / "lib" / "math_util.js").write_text(helper_js, encoding="utf-8")
        main_js = """var math_util = require("./lib/math_util");
var state = { score: 0, x: 0.0, jumps: 0, seed: 42 };
var hud = null;

var __GENESIS_PLAYTEST__ = {
    snapshot: function () {
        return {
            score: state.score,
            x: state.x,
            jumps: state.jumps,
            seed: state.seed,
            best: storage.get("best_score", 0),
        };
    },
    reset: function () {
        state.score = 0;
        state.x = 0.0;
        state.jumps = 0;
    },
    setSeed: function (s) {
        state.seed = s || 42;
    },
};

function start(id) {
    hud = CommandBuffer.new("m0_hud");
    renderer.addCommandBuffer("overlay", hud);
}

function tick(dt, id) {
    var me = entity(id);
    if (input.key("d") || input.key("right"))
        state.x = math_util.clamp(state.x + 2.5 * dt, -3.0, 3.0);
    if (input.key("a") || input.key("left"))
        state.x = math_util.clamp(state.x - 2.5 * dt, -3.0, 3.0);
    if (input.keyPressed("space")) {
        state.jumps += 1;
        state.score += 10;
        if (state.score > storage.get("best_score", 0)) {
            storage.set("best_score", state.score);
            storage.flush();
        }
    }
    me.Transform.position = vec3(state.x, 0.5 + Math.sin(engine.time * 3.0) * 0.15, 0);

    hud.clear();
    hud.drawRect(14, 14, 240, 44, color(0.08, 0.1, 0.16, 0.78));
    hud.drawText("Score: " + state.score + "  Jumps: " + state.jumps, 24, 24, 20, color(1, 0.92, 0.4, 1));
}
"""
        (proj_dir / "scripts" / "main.js").write_text(main_js, encoding="utf-8")
    else:
        # The native editor copies these same scripts. Other archetypes keep the M0 fallback.
        shutil.copyfile(game_catalog.ROOT / f"{template}.lua", proj_dir / script_rel)
        for name in modules:
            module = game_catalog.library(name)
            dest = proj_dir / "scripts/lib" / module.name
            if name == "studio" and archetype in game_catalog.TEMPLATES:
                dest.write_text(game_catalog.settings(template), encoding="utf-8")
            else:
                shutil.copyfile(module, dest)

        if archetype == "2d_platformer":
            # Generate real procedural sprites, 47-tile blob tileset, ASCII tilemap, and WAV audio!
            sys.path.insert(0, str(REPO_ROOT / "tools"))
            import genesis_asset_hub as hub

            hub.generate_image("cyber neon night skyline background", proj_dir / "textures" / "bg_sky.png", 640, 360, kind="background", remove_bg=False, project_dir=proj_dir)
            hub.generate_image("cyber neon hero knight side view", proj_dir / "textures" / "hero_sheet.png", 256, 64, kind="sprite", frames=4, remove_bg=True, project_dir=proj_dir)
            hub.generate_image("gold coin spinning orb", proj_dir / "textures" / "coin_sheet.png", 128, 32, kind="sprite", frames=4, remove_bg=True, project_dir=proj_dir)
            t3 = proj_dir / "textures" / "terrain_3x3.png"
            hub.generate_image("cyber stone neon platform tileset", t3, 192, 192, kind="tileset_3x3", remove_bg=False, project_dir=proj_dir)
            hub.expand_tileset_3x3_to_7x7(t3, proj_dir / "textures" / "terrain_7x7.png", tile_size=32)
            ascii_map = [
                "....................",
                "....................",
                "....................",
                ".............C..C...",
                "............######..",
                ".......C.C..........",
                "......#####.........",
                "....................",
                "..P..C...........G..",
                "####################",
                "####################",
            ]
            hub.generate_tilemap_from_ascii(
                ascii_map,
                proj_dir / "maps" / "level1.tilemap.json",
                "textures/terrain_7x7.png",
                tile_size=32,
                project_dir=proj_dir,
            )
            hub.generate_audio(proj_dir / "audio" / "jump.wav", audio_type="sfx", preset="jump", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "coin.wav", audio_type="sfx", preset="coin", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "victory.wav", audio_type="sfx", preset="victory", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "bgm.wav", audio_type="bgm", tempo=136, project_dir=proj_dir)

    print(f"Initialized Genesis M0 ({lang}) project at {proj_dir}")
    return 0


def cmd_pack(args: argparse.Namespace) -> int:
    proj_dir = Path(args.project).resolve()
    manifest_file = proj_dir / "genesis.project.json"
    if not manifest_file.is_file():
        print(f"ERROR: genesis.project.json not found in {proj_dir}", file=sys.stderr)
        return 1
    mdoc = json.loads(manifest_file.read_text(encoding="utf-8"))
    asset_root = (proj_dir / mdoc.get("asset_root", ".")).resolve()
    out_gpkg = Path(args.output).resolve() if args.output else (proj_dir / f"{proj_dir.name}.gpkg")
    out_gpkg.parent.mkdir(parents=True, exist_ok=True)

    staging = Path(tempfile.mkdtemp(prefix="genesis_pack_stage_"))
    try:
        stage_src = staging / "pkg"
        shutil.copytree(
            asset_root,
            stage_src,
            ignore=shutil.ignore_patterns(".*", "*.gpkg", "__pycache__", "*.jks", "*.keystore", "*.p12",
                                          "*.pfx", "*.mobileprovision", "*.p8", "*.local.json"),
        )
        if asset_root != proj_dir:
            # A package mounts the asset directory as its root. Keep window and
            # storage settings even when the manifest originally lived above it.
            (stage_src / "genesis.project.json").write_text(
                json.dumps({**mdoc, "asset_root": "."}, ensure_ascii=False) + "\n", encoding="utf-8")
        pkg_json = stage_src / "package.json"
        if not pkg_json.is_file():
            pkg_meta = {
                "name": mdoc.get("name", proj_dir.name),
                "version": mdoc.get("version", "0.1.0"),
                "format": "genesis-gpkg",
                "scene": mdoc.get("entry_scene", "scenes/main.scene.json"),
                "archetype": mdoc.get("archetype", "custom"),
                "script_language": mdoc.get("script_language", "lua"),
            }
            pkg_json.write_text(json.dumps(pkg_meta, indent=2) + "\n", encoding="utf-8")

        # Ensure canonical GENPKG01 directories required by genesis_pack.py validate
        mat_dir = stage_src / "materials"
        if not mat_dir.is_dir() or not list(mat_dir.glob("*.json")):
            mat_dir.mkdir(parents=True, exist_ok=True)
            (mat_dir / "default.material.json").write_text(
                json.dumps({"name": "default", "base_color": [1, 1, 1, 1], "metallic": 0.0, "roughness": 0.6}, indent=2)
                + "\n",
                encoding="utf-8",
            )
        cfg_dir = stage_src / "config"
        if not cfg_dir.is_dir() or not any(cfg_dir.iterdir()):
            cfg_dir.mkdir(parents=True, exist_ok=True)
            (cfg_dir / "game.json").write_text(
                json.dumps({"name": mdoc.get("name", proj_dir.name), "archetype": mdoc.get("archetype", "custom")}, indent=2)
                + "\n",
                encoding="utf-8",
            )
        tex_dir = stage_src / "textures"
        if not tex_dir.is_dir() or not any(tex_dir.iterdir()):
            tex_dir.mkdir(parents=True, exist_ok=True)
            # Minimal valid 1x1 white RGBA PNG
            def _png_chunk(ctype: bytes, data: bytes) -> bytes:
                crc = zlib.crc32(ctype + data) & 0xFFFFFFFF
                return struct.pack(">I", len(data)) + ctype + data + struct.pack(">I", crc)
            ihdr = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
            idat = zlib.compress(b"\x00\xff\xff\xff\xff")
            png_bytes = b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr) + _png_chunk(b"IDAT", idat) + _png_chunk(b"IEND", b"")
            (tex_dir / "white_1x1.png").write_bytes(png_bytes)
        sh_dir = stage_src / "shaders"
        if not sh_dir.is_dir() or not any(sh_dir.rglob("*")):
            (sh_dir / "scene").mkdir(parents=True, exist_ok=True)
            (sh_dir / "generated").mkdir(parents=True, exist_ok=True)
            src_shaders = REPO_ROOT / "src" / "genesis" / "renderer" / "shaders"
            for rel in (
                "scene/pbr_mesh.vert",
                "scene/pbr_mesh.frag",
                "generated/scene_pbr_mesh_vert.spv",
                "generated/scene_pbr_mesh_frag.spv",
                "generated/scene_pbr_mesh_vert.metal",
                "generated/scene_pbr_mesh_frag.metal",
            ):
                sp = src_shaders / rel
                if sp.is_file():
                    dst = sh_dir / rel
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(sp, dst)

        pack_script = REPO_ROOT / "tools" / "genesis_pack.py"
        subprocess.run(
            [sys.executable, str(pack_script), "build", str(stage_src), "-o", str(out_gpkg)],
            check=True,
        )
        print(f"Packed {proj_dir} -> {out_gpkg}")
        return 0
    finally:
        shutil.rmtree(staging, ignore_errors=True)


def export_web_bundle(
    target: Path,
    out_dir: Path,
    runtime_dir: Optional[Path] = None,
    width: Optional[int] = None,
    height: Optional[int] = None,
) -> Dict:
    if __package__:
        from .genesis_web import publish
    else:
        from genesis_web import publish
    return publish(target, out_dir, runtime_dir or DEFAULT_WEB_RUNTIME_DIR, width, height)


def cmd_profile_mobile(args: argparse.Namespace) -> int:
    from mobile_profile import run
    return run(args)


def cmd_export_mobile(args: argparse.Namespace) -> int:
    from genesis_mobile import export
    try:
        print(json.dumps(export(args), indent=2, ensure_ascii=False))
        return 0
    except (OSError, ValueError, subprocess.CalledProcessError, struct.error, zipfile.BadZipFile) as exc:
        print(f"Mobile export failed: {exc}", file=sys.stderr)
        return 1


def cmd_export_web(args: argparse.Namespace) -> int:
    res = export_web_bundle(
        Path(args.target),
        Path(args.output),
        runtime_dir=Path(args.runtime_dir) if args.runtime_dir else None,
        width=args.width,
        height=args.height,
    )
    if not res["ok"]:
        print(res["error"], file=sys.stderr)
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0 if res.get("ok") else 1


def cmd_preview_web(args: argparse.Namespace) -> int:
    if __package__:
        from .genesis_web import preview
    else:
        from genesis_web import preview
    return preview(args)


def cmd_bench(args: argparse.Namespace) -> int:
    bench_script = REPO_ROOT / "tools" / "genesis_bench.py"
    cmd = [sys.executable, str(bench_script), "eval", args.target, "--backends", args.backends]
    if args.all_backends:
        cmd.append("--all-backends")
    if args.out:
        cmd.extend(["--out", args.out])
    proc = subprocess.run(cmd)
    return proc.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description="Genesis Render Game CLI & Validator")
    sub = parser.add_subparsers(dest="command", required=True)

    p_exp = sub.add_parser("export-api", help="Export api_schema.json and genesis.d.lua from genesis_player")
    p_exp.add_argument("--player", default=str(DEFAULT_PLAYER))
    p_exp.add_argument("--out", default=str(REPO_ROOT / "build" / "generated_api"))
    p_exp.set_defaults(func=cmd_export_api)

    p_val = sub.add_parser("validate", help="Run Seed Debug Protocol static validation on a project or scene")
    p_val.add_argument("target", help="Path to project directory, genesis.project.json, or .scene.json")
    p_val.add_argument("--player", default=str(DEFAULT_PLAYER))
    p_val.add_argument("--schema", default=None)
    p_val.add_argument("--assets", default=None)
    p_val.add_argument("--json", action="store_true")
    p_val.set_defaults(func=cmd_validate)

    p_templates = sub.add_parser("templates", help="List Lua templates, controls and gameplay modules")
    p_templates.add_argument("--json", action="store_true")
    p_templates.set_defaults(func=cmd_templates)

    p_init = sub.add_parser("init", help="Scaffold a playable Genesis game project")
    p_init.add_argument("dir", help="Destination project directory")
    p_init.add_argument("--name", default="GenesisM0Demo")
    p_init.add_argument("--archetype", choices=sorted(KNOWN_ARCHETYPES), default="3d_physics_arcade")
    p_init.add_argument("--module", choices=sorted(game_catalog.REUSABLE), action="append", default=[],
                        help="Include another Lua gameplay module (repeatable)")
    p_init.add_argument("--lang", choices=("lua", "js"), default="lua")
    p_init.set_defaults(func=cmd_init)

    p_pack = sub.add_parser("pack", help="Pack a Genesis project directory into a single .gpkg package")
    p_pack.add_argument("project", help="Project directory containing genesis.project.json")
    p_pack.add_argument("-o", "--output", default=None, help="Output .gpkg file path")
    p_pack.set_defaults(func=cmd_pack)

    mobile = sub.add_parser("export-mobile", help="Build a native app, Android AAR, signed Android AAB or iOS IPA")
    mobile.add_argument("target", nargs="?", help="Genesis project or .gpkg. Omit for an AAR with host-provided assets")
    mobile.add_argument("--platform", choices=("ios", "ios-simulator", "android"), required=True)
    mobile.add_argument("-o", "--output", help="Product directory (required unless --check-only)")
    mobile.add_argument("--app-id", help="Explicit bundle/package ID; otherwise derive a stable per-game ID")
    mobile.add_argument("--format", choices=("aar", "aab", "ipa"), help="Android library (aar) or signed app (aab/ipa)")
    mobile.add_argument("--signing-config", help="External JSON with signing paths and identity, never passwords")
    mobile.add_argument("--version", help="Release version, e.g. 1.2.0")
    mobile.add_argument("--build-number", type=int, help="Positive release build number")
    mobile.add_argument("--app-name", help="Launcher title (defaults to entry scene or package name)")
    mobile.add_argument("--icon", help="Square PNG launcher artwork")
    mobile.add_argument("--check-only", action="store_true", help="Validate the game before requiring native tools")
    mobile.add_argument("--install", action="store_true", help="Install and launch on Android or a booted iOS simulator")
    mobile.add_argument("--device", help="Android serial or booted simulator UDID for --install")
    mobile.add_argument("--quality", choices=("scene", "adaptive", "quality", "performance"), default="adaptive",
                        help="Default 3D resolution policy for scenes without explicit scaling settings")
    mobile.add_argument("--tier", choices=("scene", "auto", "low", "medium", "high"), default="scene",
                        help="Effect budget for scenes without render.quality_tier (default: preserve authored effects)")
    mobile.add_argument("--modules", choices=("full", "auto"), default="full",
                        help="Keep all modules (default), or omit unused built-in games and decoders for a fixed package")
    mobile.add_argument("--profile", action="store_true", help="Log frame pacing, thermal, memory and CPU/GPU samples")
    mobile.add_argument("--splat-lod", type=int, metavar="POINTS",
                        help="Progressively order and cap each scene-referenced SPZ for mobile (requires NumPy)")
    mobile.add_argument("--sdl-source", help="SDL2 2.32.10 source directory")
    mobile.add_argument("--build-dir", help="Per-platform CMake build cache")
    mobile.set_defaults(func=cmd_export_mobile)

    profile = sub.add_parser("profile-mobile", help="Collect Android performance data or summarize a Player log")
    source = profile.add_mutually_exclusive_group(required=True)
    source.add_argument("--app-id", help="Already running Android --profile build (never installs or launches)")
    source.add_argument("--log", help="Offline iOS or Android Player console log")
    profile.add_argument("--device", help="Android serial, required when multiple devices are connected")
    profile.add_argument("--seconds", type=int, default=60, help="Android capture duration (default 60)")
    profile.add_argument("-o", "--output", help="New JSON report file; existing files are not overwritten")
    profile.set_defaults(func=cmd_profile_mobile)

    p_web = sub.add_parser("export-web", help="Publish a Genesis project or .gpkg as a zero-recompile WebGPU web bundle")
    p_web.add_argument("target", help="Project directory or .gpkg package")
    p_web.add_argument("-o", "--output", required=True, help="Destination static web output directory")
    p_web.add_argument("--runtime-dir", default=None, help="Directory with genesis_web_player.{html,js,wasm,data}")
    p_web.add_argument("--width", type=int, default=None)
    p_web.add_argument("--height", type=int, default=None)
    p_web.set_defaults(func=cmd_export_web)

    preview = sub.add_parser("preview-web", help="Serve a Genesis Web export on loopback until interrupted")
    preview.add_argument("directory")
    preview.add_argument("--port", type=int, default=8080)
    preview.add_argument("--open-browser", action="store_true")
    preview.set_defaults(func=cmd_preview_web)

    p_bench = sub.add_parser("bench", help="Run 6-dimension Genesis-Bench automated playability evaluation")
    p_bench.add_argument("target", help="Project directory or .gpkg package")
    p_bench.add_argument("--backends", default="metal")
    p_bench.add_argument("--all-backends", action="store_true")
    p_bench.add_argument("--out", default="")
    p_bench.set_defaults(func=cmd_bench)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
