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
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Dict, List, Optional, Set, Tuple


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
    "2d_platformer",
    "2d_top_down",
    "2d_ui_card",
    "2d_arcade",
    "3d_physics_arcade",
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
    p = Path(rel)
    if p.is_absolute():
        return p
    return (asset_root / p).resolve()


def collect_scene_asset_refs(scene_doc: Dict) -> List[Tuple[str, str]]:
    """Returns list of (category, relative_path) referenced by a Schema v2 .scene.json."""
    refs: List[Tuple[str, str]] = []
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
        if isinstance(comps.get("mesh"), dict) and isinstance(comps["mesh"].get("model"), str):
            refs.append(("components.mesh.model", comps["mesh"]["model"]))
        env = comps.get("environment")
        if isinstance(env, dict) and isinstance(env.get("hdr"), str) and env["hdr"]:
            refs.append(("components.environment.hdr", env["hdr"]))
        sc = comps.get("script")
        if isinstance(sc, dict) and isinstance(sc.get("path"), str) and sc["path"]:
            refs.append(("components.script.path", sc["path"]))
        sp = comps.get("sprite")
        if isinstance(sp, dict) and isinstance(sp.get("texture"), str) and sp["texture"]:
            if not sp["texture"].startswith("builtin:"):
                refs.append(("components.sprite.texture", sp["texture"]))
        gs = comps.get("gaussian_splat") or comps.get("gaussian")
        if isinstance(gs, dict):
            gpath = gs.get("path") or gs.get("source_path")
            if isinstance(gpath, str) and gpath:
                refs.append(("components.gaussian_splat.path", gpath))
        for ap_key in ("audio_player", "audio_player_2d", "audio_player_3d"):
            ap = comps.get(ap_key)
            if isinstance(ap, dict) and isinstance(ap.get("stream"), str) and ap["stream"]:
                refs.append((f"components.{ap_key}.stream", ap["stream"]))
    return refs


def strip_lua_comments_and_strings(src: str) -> str:
    # Replace line comments and quoted strings with spaces for clean symbol scanning
    out = re.sub(r"--\[\[[\s\S]*?\]\]", " ", src)
    out = re.sub(r"--[^\n]*", "", out)
    out = re.sub(r'"(?:\\.|[^"\\])*"', '""', out)
    out = re.sub(r"'(?:\\.|[^'\\])*'", "''", out)
    return out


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

    # 3. Check asset references inside drawTexture("...") / playFile("...") / loadScene("...")
    for fn_name, pattern in (
        ("drawTexture", r"""\bdrawTexture\s*\(\s*["']([^"']+)["']"""),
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
    for sf in scene_files:
        try:
            sdoc = json.loads(sf.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"[SCENE_JSON] {sf}: {exc}")
            continue
        if not isinstance(sdoc, dict) or not isinstance(sdoc.get("entities"), list):
            errors.append(f"[SCENE_SCHEMA] {sf}: missing 'entities' array")
            continue
        for cat, rel in collect_scene_asset_refs(sdoc):
            resolved = resolve_asset(asset_root, rel)
            if not resolved.is_file():
                errors.append(f"[ASSET_MISSING] {sf.name} ({cat}): '{rel}' not found under {asset_root}")
            elif cat.endswith("script") or cat.endswith("script.path"):
                if resolved.suffix.lower() in (".lua", ".js"):
                    checked_scripts.add(resolved)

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


def cmd_init(args: argparse.Namespace) -> int:
    proj_dir = Path(args.dir).resolve()
    (proj_dir / "scenes").mkdir(parents=True, exist_ok=True)
    (proj_dir / "scripts" / "lib").mkdir(parents=True, exist_ok=True)
    lang = args.lang
    script_rel = "scripts/main.js" if lang == "js" else "scripts/main.lua"
    archetype = args.archetype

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

    if archetype in ("2d_arcade", "2d_ui_card"):
        pass
    if archetype in ("2d_arcade", "2d_ui_card", "2d_platformer"):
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
        helper_lua = """local M = {}
function M.clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end
return M
"""
        (proj_dir / "scripts" / "lib" / "math_util.lua").write_text(helper_lua, encoding="utf-8")

        # Shared 2D runtime libs (zero C++ overhead, 4-backend pixel-identical via CommandBuffer:drawTexture)
        sprite_anim_lua = """local SpriteAnim = {}
SpriteAnim.__index = SpriteAnim

function SpriteAnim.new(texture, cols, rows, fps)
    return setmetatable({
        texture = texture,
        cols = cols or 1,
        rows = rows or 1,
        fps = fps or 8,
        time = 0,
        frame = 0,
        flip_x = false,
    }, SpriteAnim)
end

function SpriteAnim:update(dt, playing)
    if playing == false then
        self.frame = 0
        return
    end
    self.time = self.time + dt
    local total = math.max(1, self.cols * self.rows)
    self.frame = math.floor(self.time * self.fps) % total
end

function SpriteAnim:draw(cb, x, y, w, h, tint)
    local col = self.frame % self.cols
    local row = math.floor(self.frame / self.cols)
    local u0 = col / self.cols
    local u1 = (col + 1) / self.cols
    local v0 = row / self.rows
    local v1 = (row + 1) / self.rows
    if self.flip_x then u0, u1 = u1, u0 end
    cb:drawTexture(self.texture, x, y, w, h, tint or color(1, 1, 1, 1), vec2(u0, v0), vec2(u1, v1), 0, "alpha", true)
end

return SpriteAnim
"""
        juice_lua = """local Juice = {}
Juice.__index = Juice

function Juice.new()
    return setmetatable({ shake_t = 0, shake_mag = 0, hitstop = 0, texts = {} }, Juice)
end

function Juice:shake(mag, duration)
    self.shake_mag = math.max(self.shake_mag, mag or 6)
    self.shake_t = math.max(self.shake_t, duration or 0.18)
end

function Juice:popup(text, x, y, col)
    self.texts[#self.texts + 1] = { text = text, x = x, y = y, col = col or color(1, 0.92, 0.35, 1), life = 0.75, max_life = 0.75 }
end

function Juice:update(dt)
    if self.shake_t > 0 then self.shake_t = math.max(0, self.shake_t - dt) end
    if self.shake_t <= 0 then self.shake_mag = 0 end
    local i = 1
    while i <= #self.texts do
        local item = self.texts[i]
        item.life = item.life - dt
        item.y = item.y - 36 * dt
        if item.life <= 0 then table.remove(self.texts, i) else i = i + 1 end
    end
end

function Juice:offset()
    if self.shake_t <= 0 then return 0, 0 end
    local s = self.shake_mag * (self.shake_t / 0.18)
    return math.sin(engine.time * 95) * s, math.cos(engine.time * 117) * s
end

function Juice:draw(cb, ox, oy)
    ox = ox or 0; oy = oy or 0
    for i = 1, #self.texts do
        local item = self.texts[i]
        local a = math.max(0, math.min(1, item.life / item.max_life))
        cb:drawText(item.text, item.x + ox, item.y + oy, 18, color(item.col.r, item.col.g, item.col.b, a), "center", 0.16)
    end
end

return Juice
"""
        tilemap_lua = """local Tilemap = {}
Tilemap.__index = Tilemap

function Tilemap.new(spec)
    return setmetatable({
        width = spec.width,
        height = spec.height,
        tile_size = spec.tile_size or 32,
        texture = spec.texture,
        cols = spec.cols or 7,
        rows = spec.rows or 7,
        tiles = spec.tiles,
    }, Tilemap)
end

function Tilemap:isSolid(tx, ty)
    if tx < 0 or ty < 0 or tx >= self.width or ty >= self.height then return true end
    return (self.tiles[ty * self.width + tx + 1] or 0) > 0
end

function Tilemap:collideRect(x, y, w, h)
    local ts = self.tile_size
    local x0 = math.floor(x / ts)
    local y0 = math.floor(y / ts)
    local x1 = math.floor((x + w - 0.01) / ts)
    local y1 = math.floor((y + h - 0.01) / ts)
    for ty = y0, y1 do
        for tx = x0, x1 do
            if self:isSolid(tx, ty) then return true end
        end
    end
    return false
end

function Tilemap:draw(cb, ox, oy)
    ox = ox or 0; oy = oy or 0
    local ts = self.tile_size
    for ty = 0, self.height - 1 do
        for tx = 0, self.width - 1 do
            local tid = self.tiles[ty * self.width + tx + 1] or 0
            if tid > 0 then
                local idx = tid - 1
                local c = idx % self.cols
                local r = math.floor(idx / self.cols)
                cb:drawTexture(
                    self.texture,
                    tx * ts + ox, ty * ts + oy, ts, ts,
                    color(1, 1, 1, 1),
                    vec2(c / self.cols, r / self.rows),
                    vec2((c + 1) / self.cols, (r + 1) / self.rows),
                    0, "alpha", true
                )
            end
        end
    end
end

return Tilemap
"""
        (proj_dir / "scripts" / "lib" / "sprite_anim.lua").write_text(sprite_anim_lua, encoding="utf-8")
        (proj_dir / "scripts" / "lib" / "juice.lua").write_text(juice_lua, encoding="utf-8")
        (proj_dir / "scripts" / "lib" / "tilemap.lua").write_text(tilemap_lua, encoding="utf-8")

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
            tmap_info = hub.generate_tilemap_from_ascii(
                ascii_map,
                proj_dir / "maps" / "level1.tilemap.json",
                "textures/terrain_7x7.png",
                tile_size=32,
                project_dir=proj_dir,
            )
            tmap_doc = json.loads((proj_dir / "maps" / "level1.tilemap.json").read_text(encoding="utf-8"))
            hub.generate_audio(proj_dir / "audio" / "jump.wav", audio_type="sfx", preset="jump", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "coin.wav", audio_type="sfx", preset="coin", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "victory.wav", audio_type="sfx", preset="victory", project_dir=proj_dir)
            hub.generate_audio(proj_dir / "audio" / "bgm.wav", audio_type="bgm", tempo=136, project_dir=proj_dir)

            tiles_lua = ",".join(str(t) for t in tmap_doc["tiles"])
            objs_lua = ",\n".join(
                f'    {{ type = "{o["type"]}", x = {o["x"]:.1f}, y = {o["y"]:.1f} }}'
                for o in tmap_doc["objects"]
            )
            level_lua = (
                "return {\n"
                f"  width = {tmap_doc['width']},\n"
                f"  height = {tmap_doc['height']},\n"
                f"  tile_size = {tmap_doc['tile_size']},\n"
                '  texture = "textures/terrain_7x7.png",\n'
                "  cols = 7, rows = 7,\n"
                f"  tiles = {{{tiles_lua}}},\n"
                f"  objects = {{\n{objs_lua}\n  }}\n"
                "}\n"
            )
            (proj_dir / "scripts" / "lib" / "level1_data.lua").write_text(level_lua, encoding="utf-8")

            main_lua = """local SpriteAnim = require("lib.sprite_anim")
local Tilemap = require("lib.tilemap")
local Juice = require("lib.juice")
local level_data = require("lib.level1_data")

local map = Tilemap.new(level_data)
local hero_anim = SpriteAnim.new("textures/hero_sheet.png", 4, 1, 9)
local coin_anim = SpriteAnim.new("textures/coin_sheet.png", 4, 1, 8)
local juice = Juice.new()
local canvas = nil
local bgm_voice = 0

local state = {
    phase = "title",
    px = 64, py = 240, vx = 0, vy = 0,
    pw = 24, ph = 28, on_ground = false,
    score = 0, coins = {}, goal_x = 560, goal_y = 256,
    seed = 42,
}

local function reset_level()
    state.phase = "play"
    state.vx, state.vy = 0, 0
    state.on_ground = false
    state.score = 0
    state.coins = {}
    for i = 1, #level_data.objects do
        local o = level_data.objects[i]
        if o.type == "player_spawn" then
            state.px = o.x - state.pw * 0.5
            state.py = o.y - state.ph * 0.5
        elseif o.type == "coin" then
            state.coins[#state.coins + 1] = { x = o.x, y = o.y, taken = false }
        elseif o.type == "goal" then
            state.goal_x, state.goal_y = o.x, o.y
        end
    end
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            px = state.px,
            py = state.py,
            score = state.score,
            on_ground = state.on_ground,
            best = storage:get("best_score", 0),
            seed = state.seed,
        }
    end,
    reset = function()
        state.phase = "title"
        state.score = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function start(id)
    canvas = CommandBuffer.new("platformer_2d")
    renderer:addCommandBuffer("after_post", canvas)
    bgm_voice = audio:playFile("audio/bgm.wav", -14.0, "Master", 1.0, true)
end

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    juice:update(dt)
    local ox, oy = juice:offset()

    canvas:clear()
    canvas:drawTexture("textures/bg_sky.png", 0, 0, w, h)
    map:draw(canvas, ox, oy)

    game_ui:begin()
    if state.phase == "title" then
        game_ui:panel(w * 0.5 - 150, h * 0.5 - 72, 300, 144)
        game_ui:label("NEON PLATFORMER", w * 0.5, h * 0.5 - 52, 24, color(0.35, 0.90, 1.0, 1), "center")
        if game_ui:button("start", "Start Adventure", w * 0.5 - 92, h * 0.5, 184, 44) or input:keyPressed("space") then
            reset_level()
        end
        return
    end

    if state.phase == "play" then
        local move = 0
        if input:key("d") or input:key("right") then move = move + 1 end
        if input:key("a") or input:key("left") then move = move - 1 end
        state.vx = move * 165.0
        if move < 0 then hero_anim.flip_x = true elseif move > 0 then hero_anim.flip_x = false end
        if (input:keyPressed("space") or input:keyPressed("w") or input:keyPressed("up")) and state.on_ground then
            state.vy = -310.0
            state.on_ground = false
            audio:playFile("audio/jump.wav", -6.0)
        end
        state.vy = math.min(480.0, state.vy + 760.0 * dt)

        local nx = state.px + state.vx * dt
        if not map:collideRect(nx, state.py, state.pw, state.ph) then state.px = nx end
        local ny = state.py + state.vy * dt
        if not map:collideRect(state.px, ny, state.pw, state.ph) then
            state.py = ny
            state.on_ground = false
        else
            if state.vy > 0 then state.on_ground = true end
            state.vy = 0
        end

        local cx, cy = state.px + state.pw * 0.5, state.py + state.ph * 0.5
        for i = 1, #state.coins do
            local c = state.coins[i]
            if not c.taken then
                local dx, dy = cx - c.x, cy - c.y
                if dx * dx + dy * dy < 24 * 24 then
                    c.taken = true
                    state.score = state.score + 10
                    audio:playFile("audio/coin.wav", -5.0)
                    juice:shake(4, 0.14)
                    juice:popup("+10", c.x, c.y - 12)
                    if state.score > storage:get("best_score", 0) then
                        storage:set("best_score", state.score)
                        storage:flush()
                    end
                end
            end
        end
        if math.abs(cx - state.goal_x) < 22 and math.abs(cy - state.goal_y) < 28 then
            state.phase = "victory"
            audio:playFile("audio/victory.wav", -4.0)
            juice:shake(7, 0.25)
        end
    end

    hero_anim:update(dt, math.abs(state.vx) > 5 or not state.on_ground)
    coin_anim:update(dt, true)
    for i = 1, #state.coins do
        local c = state.coins[i]
        if not c.taken then coin_anim:draw(canvas, c.x - 12 + ox, c.y - 12 + oy, 24, 24) end
    end
    canvas:drawRect(state.goal_x - 10 + ox, state.goal_y - 16 + oy, 20, 32, color(1.0, 0.32, 0.68, 0.92))
    hero_anim:draw(canvas, state.px - 6 + ox, state.py - 8 + oy, 36, 36)
    juice:draw(canvas, ox, oy)

    game_ui:label(string.format("Score: %d   Best: %d", state.score, storage:get("best_score", 0)), 16, 12, 18, color(1, 0.94, 0.5, 1))
    if state.phase == "victory" then
        game_ui:panel(w * 0.5 - 120, h * 0.5 - 56, 240, 112)
        game_ui:label("STAGE CLEAR!", w * 0.5, h * 0.5 - 38, 22, color(0.35, 1.0, 0.55, 1), "center")
        if game_ui:button("retry", "Play Again", w * 0.5 - 75, h * 0.5 + 4, 150, 38) then reset_level() end
    end
end
"""
        elif archetype == "2d_ui_card":
            main_lua = """local math_util = require("lib.math_util")
local state = {
    phase = "title",
    turn = 1,
    player_hp = 30,
    player_max_hp = 30,
    player_shield = 0,
    enemy_hp = 24,
    enemy_max_hp = 24,
    seed = 42,
    log = "Welcome to Duel Arena",
}

local function reset_run()
    state.phase = "play"
    state.turn = 1
    state.player_hp = state.player_max_hp
    state.player_shield = 0
    state.enemy_hp = state.enemy_max_hp
    state.log = "Choose a card!"
end

local function enemy_turn()
    if state.enemy_hp <= 0 then
        state.phase = "victory"
        local wins = storage:get("wins", 0) + 1
        storage:set("wins", wins)
        storage:flush()
        state.log = "Victory!"
        return
    end
    local dmg = math.max(0, 5 - state.player_shield)
    state.player_shield = 0
    state.player_hp = math_util.clamp(state.player_hp - dmg, 0, state.player_max_hp)
    state.turn = state.turn + 1
    if state.player_hp <= 0 then
        state.phase = "defeat"
        state.log = "Defeated!"
    end
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            turn = state.turn,
            player_hp = state.player_hp,
            player_shield = state.player_shield,
            enemy_hp = state.enemy_hp,
            wins = storage:get("wins", 0),
            seed = state.seed,
        }
    end,
    reset = function()
        state.phase = "title"
        state.turn = 1
        state.player_hp = state.player_max_hp
        state.enemy_hp = state.enemy_max_hp
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    game_ui:begin()
    game_ui:panel(16, 16, w - 32, h - 32, color(0.08, 0.10, 0.16, 0.94), color(0.32, 0.48, 0.78, 0.95), 2)

    if state.phase == "title" then
        game_ui:label("GENESIS CARD DUEL", w * 0.5, h * 0.28, 30, color(1, 0.90, 0.45, 1), "center")
        if game_ui:button("start", "Start Duel", w * 0.5 - 90, h * 0.52, 180, 46) then
            reset_run()
        end
        return
    end

    game_ui:label(string.format("Player HP %d/%d  Shield %d", state.player_hp, state.player_max_hp, state.player_shield), 36, 34, 18, color(0.65, 0.95, 0.72, 1))
    game_ui:progressBar(36, 60, w * 0.42, 18, state.player_hp / state.player_max_hp, color(0.24, 0.84, 0.46, 1))
    game_ui:label(string.format("Enemy HP %d/%d", state.enemy_hp, state.enemy_max_hp), w * 0.54, 34, 18, color(1.0, 0.62, 0.56, 1))
    game_ui:progressBar(w * 0.54, 60, w * 0.40, 18, state.enemy_hp / state.enemy_max_hp, color(0.90, 0.28, 0.28, 1))
    game_ui:label(state.log, w * 0.5, h * 0.42, 20, color(0.92, 0.95, 1.0, 1), "center")

    if state.phase == "play" then
        local bw = math.max(96, (w - 112) / 3)
        local by = h - 96
        if game_ui:button("card_strike", "Strike (8)", 36, by, bw, 50) then
            state.enemy_hp = math_util.clamp(state.enemy_hp - 8, 0, state.enemy_max_hp)
            state.log = "Dealt 8 damage!"
            enemy_turn()
        end
        if game_ui:button("card_guard", "Guard (+6)", 56 + bw, by, bw, 50) then
            state.player_shield = state.player_shield + 6
            state.log = "Raised +6 shield!"
            enemy_turn()
        end
        if game_ui:button("card_heal", "Heal (+6)", 76 + bw * 2, by, bw, 50) then
            state.player_hp = math_util.clamp(state.player_hp + 6, 0, state.player_max_hp)
            state.log = "Healed +6 HP!"
            enemy_turn()
        end
    else
        if game_ui:button("retry", "Play Again", w * 0.5 - 90, h - 96, 180, 46) then
            reset_run()
        end
    end
end
"""
        elif archetype == "2d_arcade":
            main_lua = """local math_util = require("lib.math_util")
local state = { phase = "title", px = 160, py = 120, tx = 240, ty = 90, score = 0, seed = 42 }
local canvas = nil

local function start_run()
    state.phase = "play"
    state.px = renderer.width * 0.3
    state.py = renderer.height * 0.5
    state.tx = renderer.width * 0.72
    state.ty = renderer.height * 0.5
    state.score = 0
end

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            phase = state.phase,
            px = state.px,
            py = state.py,
            score = state.score,
            best = storage:get("best_score", 0),
            seed = state.seed,
        }
    end,
    reset = function()
        state.phase = "title"
        state.score = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function start(id)
    canvas = CommandBuffer.new("arcade_2d")
    renderer:addCommandBuffer("after_post", canvas)
end

function tick(dt, id)
    local w = renderer.width
    local h = renderer.height
    canvas:clear()
    canvas:drawRect(0, 0, w, h, color(0.06, 0.08, 0.14, 1.0))

    game_ui:begin()
    if state.phase == "title" then
        game_ui:panel(w * 0.5 - 140, h * 0.5 - 70, 280, 140)
        game_ui:label("2D ARCADE RUNNER", w * 0.5, h * 0.5 - 52, 22, color(1, 0.9, 0.4, 1), "center")
        if game_ui:button("start", "Start Game", w * 0.5 - 75, h * 0.5, 150, 42) or input:keyPressed("space") then
            start_run()
        end
        return
    end

    local spd = 190.0 * dt
    if input:key("d") or input:key("right") then state.px = math_util.clamp(state.px + spd, 20, w - 20) end
    if input:key("a") or input:key("left") then state.px = math_util.clamp(state.px - spd, 20, w - 20) end
    if input:key("s") or input:key("down") then state.py = math_util.clamp(state.py + spd, 20, h - 20) end
    if input:key("w") or input:key("up") then state.py = math_util.clamp(state.py - spd, 20, h - 20) end

    local dx = state.px - state.tx
    local dy = state.py - state.ty
    if (dx * dx + dy * dy) < (28 * 28) or input:keyPressed("space") then
        state.score = state.score + 10
        state.tx = 40 + ((state.score * 37) % math.max(80, math.floor(w - 80)))
        state.ty = 50 + ((state.score * 23) % math.max(80, math.floor(h - 90)))
        if state.score > storage:get("best_score", 0) then
            storage:set("best_score", state.score)
            storage:flush()
        end
    end

    canvas:drawRect(state.tx - 10, state.ty - 10, 20, 20, color(1.0, 0.78, 0.22, 1.0))
    canvas:drawRect(state.px - 12, state.py - 12, 24, 24, color(0.28, 0.85, 1.0, 1.0))
    game_ui:label(string.format("Score: %d   Best: %d", state.score, storage:get("best_score", 0)), 18, 14, 18, color(1, 0.95, 0.65, 1))
end
"""
        else:
            main_lua = """local math_util = require("lib.math_util")
local state = { score = 0, x = 0.0, jumps = 0, seed = 42 }
local hud = nil

__GENESIS_PLAYTEST__ = {
    snapshot = function()
        return {
            score = state.score,
            x = state.x,
            jumps = state.jumps,
            seed = state.seed,
            best = storage:get("best_score", 0),
        }
    end,
    reset = function()
        state.score = 0
        state.x = 0.0
        state.jumps = 0
    end,
    setSeed = function(s)
        state.seed = s or 42
        math.randomseed(state.seed)
    end,
}

function start(id)
    hud = CommandBuffer.new("m0_hud")
    renderer:addCommandBuffer("overlay", hud)
end

function tick(dt, id)
    local me = entity(id)
    if input:key("d") or input:key("right") then
        state.x = math_util.clamp(state.x + 2.5 * dt, -3.0, 3.0)
    end
    if input:key("a") or input:key("left") then
        state.x = math_util.clamp(state.x - 2.5 * dt, -3.0, 3.0)
    end
    if input:keyPressed("space") then
        state.jumps = state.jumps + 1
        state.score = state.score + 10
        if state.score > storage:get("best_score", 0) then
            storage:set("best_score", state.score)
            storage:flush()
        end
    end
    me.Transform.position = vec3(state.x, 0.5 + math.sin(engine.time * 3.0) * 0.15, 0)

    hud:clear()
    hud:drawRect(14, 14, 240, 44, color(0.08, 0.1, 0.16, 0.78))
    hud:drawText(string.format("Score: %d  Jumps: %d", state.score, state.jumps), 24, 24, 20, color(1, 0.92, 0.4, 1))
end
"""
        (proj_dir / "scripts" / "main.lua").write_text(main_lua, encoding="utf-8")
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
            ignore=shutil.ignore_patterns(".*", "*.gpkg", "__pycache__"),
        )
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
    """Publish any Genesis project or .gpkg as a zero-recompile WebGPU web bundle."""
    src = target.resolve()
    dst = out_dir.resolve()
    dst.mkdir(parents=True, exist_ok=True)

    title = src.stem
    win_w = width or 960
    win_h = height or 540

    if src.is_file() and src.suffix.lower() == ".gpkg":
        slug = re.sub(r"[^a-zA-Z0-9_-]+", "_", src.stem).strip("_") or "game"
        gpkg_dst = dst / f"{slug}.gpkg"
        if src != gpkg_dst:
            shutil.copy2(src, gpkg_dst)
    else:
        proj_dir = src.parent if src.is_file() else src
        manifest_path = proj_dir / "genesis.project.json"
        if manifest_path.is_file():
            try:
                mdoc = json.loads(manifest_path.read_text(encoding="utf-8"))
                title = (mdoc.get("window") or {}).get("title") or mdoc.get("name") or proj_dir.name
                if width is None:
                    win_w = int((mdoc.get("window") or {}).get("width", win_w))
                if height is None:
                    win_h = int((mdoc.get("window") or {}).get("height", win_h))
            except Exception:
                pass
        slug = re.sub(r"[^a-zA-Z0-9_-]+", "_", proj_dir.name).strip("_") or "game"
        gpkg_dst = dst / f"{slug}.gpkg"
        pproc = subprocess.run(
            [sys.executable, str(Path(__file__).resolve()), "pack", str(proj_dir), "-o", str(gpkg_dst)],
            capture_output=True,
            text=True,
        )
        if pproc.returncode != 0 or not gpkg_dst.is_file():
            return {"ok": False, "error": f"Failed to pack project {proj_dir}: {pproc.stderr or pproc.stdout}"}

    rt_dir = (runtime_dir or DEFAULT_WEB_RUNTIME_DIR).resolve()
    shell_html = rt_dir / "genesis_web_player.html"
    runtime_files = [
        rt_dir / "genesis_web_player.js",
        rt_dir / "genesis_web_player.wasm",
        rt_dir / "genesis_web_player.data",
    ]
    runtime_bundled = shell_html.is_file() and all(p.is_file() for p in runtime_files[:2])
    copied_runtime: List[str] = []

    if runtime_bundled:
        for rf in runtime_files:
            if rf.is_file():
                shutil.copy2(rf, dst / rf.name)
                copied_runtime.append(rf.name)
        html_text = shell_html.read_text(encoding="utf-8")
        boot_cfg = (
            f"<script>"
            f"window.GENESIS_DEFAULT_PACKAGE={json.dumps('./' + gpkg_dst.name)};"
            f"window.GENESIS_DEFAULT_WIDTH={int(win_w)};"
            f"window.GENESIS_DEFAULT_HEIGHT={int(win_h)};"
            f"</script>"
        )
        html_text = html_text.replace(
            "<title>Genesis WebGPU Player</title>",
            f"<title>{title} · Genesis WebGPU</title>",
        )
        html_text = html_text.replace("</head>", f"  {boot_cfg}\n</head>", 1)
        (dst / "index.html").write_text(html_text, encoding="utf-8")
    else:
        fallback_html = (
            "<!doctype html><html><head><meta charset='utf-8'/>"
            f"<title>{title} · Genesis WebGPU</title></head><body style='background:#0b0f1a;color:#e2e8f0;font-family:sans-serif;padding:32px'>"
            f"<h1>{title}</h1>"
            f"<p>Game package <code>{gpkg_dst.name}</code> is ready, but the prebuilt Emscripten WebGPU runtime "
            "(<code>genesis_web_player.js/.wasm</code>) was not found in <code>build-web/bin/</code>.</p>"
            "<p>Build it once with: <code>bash scripts/build_web_player.sh</code>, then re-run <code>genesis_cli.py export-web</code>.</p>"
            "</body></html>\n"
        )
        (dst / "index.html").write_text(fallback_html, encoding="utf-8")

    serve_sh = dst / "serve.sh"
    serve_sh.write_text(
        "#!/usr/bin/env bash\n"
        "set -euo pipefail\n"
        "PORT=\"${1:-8080}\"\n"
        "echo \"Serving Genesis WebGPU game at http://localhost:${PORT}/\"\n"
        "python3 -m http.server \"${PORT}\" --directory \"$(cd \"$(dirname \"$0\")\" && pwd)\"\n",
        encoding="utf-8",
    )
    try:
        os.chmod(serve_sh, 0o755)
    except OSError:
        pass

    return {
        "ok": True,
        "out_dir": str(dst),
        "index_html": str(dst / "index.html"),
        "gpkg": str(gpkg_dst),
        "gpkg_bytes": gpkg_dst.stat().st_size,
        "runtime_bundled": runtime_bundled,
        "runtime_files": copied_runtime,
        "window": {"width": win_w, "height": win_h, "title": title},
        "serve_command": f"python3 -m http.server 8080 --directory {dst}",
    }


def cmd_export_web(args: argparse.Namespace) -> int:
    res = export_web_bundle(
        Path(args.target),
        Path(args.output),
        runtime_dir=Path(args.runtime_dir) if args.runtime_dir else None,
        width=args.width,
        height=args.height,
    )
    print(json.dumps(res, indent=2, ensure_ascii=False))
    return 0 if res.get("ok") else 1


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

    p_init = sub.add_parser("init", help="Scaffold a minimal verified M0 Genesis game project")
    p_init.add_argument("dir", help="Destination project directory")
    p_init.add_argument("--name", default="GenesisM0Demo")
    p_init.add_argument("--archetype", default="3d_physics_arcade")
    p_init.add_argument("--lang", choices=("lua", "js"), default="lua")
    p_init.set_defaults(func=cmd_init)

    p_pack = sub.add_parser("pack", help="Pack a Genesis project directory into a single .gpkg package")
    p_pack.add_argument("project", help="Project directory containing genesis.project.json")
    p_pack.add_argument("-o", "--output", default=None, help="Output .gpkg file path")
    p_pack.set_defaults(func=cmd_pack)

    p_web = sub.add_parser("export-web", help="Publish a Genesis project or .gpkg as a zero-recompile WebGPU web bundle")
    p_web.add_argument("target", help="Project directory or .gpkg package")
    p_web.add_argument("-o", "--output", required=True, help="Destination static web output directory")
    p_web.add_argument("--runtime-dir", default=None, help="Directory with genesis_web_player.{html,js,wasm,data}")
    p_web.add_argument("--width", type=int, default=None)
    p_web.add_argument("--height", type=int, default=None)
    p_web.set_defaults(func=cmd_export_web)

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
