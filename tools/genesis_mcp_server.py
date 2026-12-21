#!/usr/bin/env python3
"""
Genesis Render - Standard MCP (Model Context Protocol) Studio Server (stdio JSON-RPC 2.0)

Exposes Genesis-Render's authoritative API schema, project scaffolding, Seed Debug Protocol
static validator, headless 4-backend playtest driver (with semantic GameUI button clicking),
and .gpkg packager to external Coding Agents (Codex, Claude Code, Cursor, OpenCode, OhMyGame).

Requires NumPy and Pillow for the bundled asset and playtest tools.

Example client registration:
  codex mcp add genesis-render -- python3 /abs/path/to/tools/genesis_mcp_server.py
  claude mcp add genesis-render -- python3 /abs/path/to/tools/genesis_mcp_server.py
"""

import json
import subprocess
import sys
import threading
import uuid
from pathlib import Path
from typing import Any, Dict, List, Optional


REPO_ROOT = Path(__file__).resolve().parent.parent
PLAYER_BIN = REPO_ROOT / "build" / "bin" / "genesis_player"
CLI_PY = REPO_ROOT / "tools" / "genesis_cli.py"
MAX_SESSIONS = 4

sys.path.insert(0, str(REPO_ROOT / "tools"))
import genesis_asset_hub as asset_hub  # noqa: E402
import genesis_bench  # noqa: E402
import genesis_cli  # noqa: E402
import genesis_editor_mcp  # noqa: E402
import game_catalog  # noqa: E402


TOOLS: List[Dict[str, Any]] = [
    *genesis_editor_mcp.TOOLS,
    {
        "name": "genesis_get_api_schema",
        "description": (
            "Export or read Genesis-Render's authoritative RTTI script API schema "
            "(types, properties, methods, globals) to prevent hallucinated engine APIs."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "out_dir": {
                    "type": "string",
                    "description": "Optional directory to write api_schema.json, genesis.d.lua, and genesis.d.ts",
                },
                "type_filter": {
                    "type": "string",
                    "description": "Optional substring filter on type names to return compact details",
                },
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_get_scene_schema",
        "description": "Read scene component JSON fields, UI bindings and prefab examples. Complements script RTTI.",
        "inputSchema": {"type": "object", "properties": {"compact": {"type": "boolean"}},
                        "additionalProperties": False},
    },
    {
        "name": "genesis_list_templates",
        "description": "List built-in Lua game templates, controls, default playtests and reusable modules.",
        "inputSchema": {"type": "object", "properties": {}, "additionalProperties": False},
    },
    {
        "name": "genesis_init_project",
        "description": "Scaffold a verified Genesis-Render game project from an archetype template.",
        "inputSchema": {
            "type": "object",
            "required": ["dir"],
            "properties": {
                "dir": {"type": "string", "description": "Destination project directory path"},
                "name": {"type": "string", "default": "GenesisGame"},
                "archetype": {
                    "type": "string",
                    "enum": list(game_catalog.TEMPLATES),
                    "default": "3d_physics_arcade",
                },
                "lang": {"type": "string", "enum": ["lua", "js"], "default": "lua"},
                "modules": {"type": "array", "uniqueItems": True,
                            "items": {"type": "string", "enum": list(game_catalog.REUSABLE)}},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_validate_project",
        "description": (
            "Run proactive Seed Debug Protocol static validation on a Genesis project or .scene.json "
            "(manifest, scene schema, missing assets, require() graph, and reflected API symbols)."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["target"],
            "properties": {
                "target": {"type": "string", "description": "Project dir, genesis.project.json, or .scene.json"},
                "assets": {"type": "string", "description": "Optional asset_root override for standalone scene"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_pack_gpkg",
        "description": "Package a Genesis project directory into a single portable GENPKG01 .gpkg archive.",
        "inputSchema": {
            "type": "object",
            "required": ["project"],
            "properties": {
                "project": {"type": "string", "description": "Project directory containing genesis.project.json"},
                "output": {"type": "string", "description": "Optional destination .gpkg path"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_playtest_open",
        "description": (
            "Open a headless or windowed Genesis playtest session on OpenGL, Vulkan, Metal, or WebGPU. "
            "Returns session_id, scene_ui (authored widgets before script start), entities, visible ui_widgets "
            "and __GENESIS_PLAYTEST__.snapshot."
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "project": {"type": "string"},
                "scene": {"type": "string"},
                "package": {"type": "string"},
                "asset_root": {"type": "string"},
                "backend": {"type": "string", "enum": ["metal", "gl", "vulkan", "webgpu"], "default": "metal"},
                "width": {"type": "integer", "default": 640},
                "height": {"type": "integer", "default": 360},
                "headless": {"type": "boolean", "default": True},
                "fixed_dt": {"type": "number", "default": 0.0166667},
                "seed": {"type": "integer", "default": 42},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_playtest_act",
        "description": (
            "Send deterministic input/bridge actions to an active playtest session "
            "(press, key_down, key_up, move, click, drag, click_button, wheel, text, wait, bridge). "
            "drag holds button 0..2 from (x,y) to (to_x,to_y) over 2..180 frames, then releases."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["session_id", "actions"],
            "properties": {
                "session_id": {"type": "string"},
                "actions": {"type": "array", "items": {"type": "object"}},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_playtest_inspect",
        "description": "Inspect active session state (entities, physics, audio, ui_widgets, snapshot, script_errors).",
        "inputSchema": {
            "type": "object",
            "required": ["session_id"],
            "properties": {"session_id": {"type": "string"}},
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_playtest_capture",
        "description": "Capture current (or target frame) RGBA screenshot PNG with blank-frame detection.",
        "inputSchema": {
            "type": "object",
            "required": ["session_id"],
            "properties": {
                "session_id": {"type": "string"},
                "path": {"type": "string", "description": "Optional output PNG path"},
                "frame": {"type": "integer", "description": "Optional target frame to advance to before capture"},
                "model_assets": {"type": "object", "maxProperties": 8,
                                 "propertyNames": {"pattern": "^models/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\\.glb$"},
                                 "additionalProperties": {"type": "string", "maxLength": 48},
                                 "description": "Map GLB paths to required parent names (empty for any). "
                                                "Returns models_in_view and model_rects [left,top,right,bottom] "
                                                "in capture pixels, not occlusion."},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_playtest_close",
        "description": "Close an open playtest session and release GPU resources.",
        "inputSchema": {
            "type": "object",
            "required": ["session_id"],
            "properties": {"session_id": {"type": "string"}},
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_generate_image",
        "description": (
            "Generate a 2D game image, multi-frame sprite sheet, background, or 3x3 tileset "
            "(uses remote API when GENESIS_IMAGE_API_URL/KEY are set, else shaded procedural pixel art) "
            "with optional border flood-fill background removal."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["prompt", "out_path"],
            "properties": {
                "prompt": {"type": "string"},
                "out_path": {"type": "string"},
                "project_dir": {"type": "string"},
                "width": {"type": "integer", "default": 256},
                "height": {"type": "integer", "default": 256},
                "kind": {"type": "string", "enum": ["sprite", "background", "tileset_3x3"], "default": "sprite"},
                "frames": {"type": "integer", "default": 1},
                "remove_bg": {"type": "boolean", "default": True},
                "provider": {"type": "string", "enum": ["auto", "external", "procedural"], "default": "auto"},
                "capability": {"type": "string", "default": ""},
                "max_credits": {"type": "integer", "minimum": 1, "maximum": 30, "default": 30},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_process_spritesheet",
        "description": (
            "Post-process 2D art: remove background ('remove_bg'), split a grid sprite sheet ('grid_split'), "
            "or extract aligned frames from a video into a horizontal spritesheet ('video_to_sheet')."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["mode", "src_path", "out_path"],
            "properties": {
                "mode": {"type": "string", "enum": ["remove_bg", "grid_split", "video_to_sheet"]},
                "src_path": {"type": "string"},
                "out_path": {"type": "string"},
                "cols": {"type": "integer", "default": 4},
                "rows": {"type": "integer", "default": 1},
                "frame_count": {"type": "integer", "default": 6},
                "frame_size": {"type": "integer", "default": 128},
                "remove_bg": {"type": "boolean", "default": True},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_generate_tilemap",
        "description": (
            "Expand a 3x3 tileset into a 7x7 47-tile Blobset (optional) and compile an ASCII level layout "
            "into an auto-tiled tilemap.json with object spawns."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["ascii_rows", "out_json", "tileset_texture"],
            "properties": {
                "ascii_rows": {"type": "array", "items": {"type": "string"}},
                "out_json": {"type": "string"},
                "tileset_texture": {"type": "string"},
                "src_3x3_png": {"type": "string"},
                "out_7x7_png": {"type": "string"},
                "tile_size": {"type": "integer", "default": 32},
                "solid_chars": {"type": "string", "default": "#="},
                "project_dir": {"type": "string"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_generate_audio",
        "description": (
            "Synthesize 44.1kHz stereo WAV game audio: 12 built-in SFX presets "
            "(jump, coin, laser, hit, explosion, powerup, victory, gameover, heal, click, card, shield) "
            "or looping BGM directly from ABC music notation."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["out_wav"],
            "properties": {
                "out_wav": {"type": "string"},
                "audio_type": {"type": "string", "enum": ["sfx", "bgm"], "default": "sfx"},
                "preset": {"type": "string", "default": "coin"},
                "abc_notation": {"type": "string", "default": ""},
                "tempo": {"type": "number", "default": 128},
                "pitch_scale": {"type": "number", "default": 1.0},
                "project_dir": {"type": "string"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_search_assets",
        "description": "Search built-in Genesis-Render models/textures/audio and optionally copy matches into a project.",
        "inputSchema": {
            "type": "object",
            "properties": {
                "query": {"type": "string", "default": ""},
                "media_type": {"type": "string", "enum": ["all", "model", "texture", "audio"], "default": "all"},
                "copy_to_project": {"type": "string"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_generate_3d_asset",
        "description": (
            "Generate a 2K PBR 3D GLB model. Select external for the configured local CLI only; "
            "auto also supports GENESIS_3D_API_URL or lists reusable built-in GLBs."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["prompt", "out_glb"],
            "properties": {
                "prompt": {"type": "string"},
                "out_glb": {"type": "string"},
                "project_dir": {"type": "string"},
                "image_path": {"type": "string", "description": "Optional reference PNG/JPG for image->3D"},
                "face_limit": {"type": "integer", "default": 40000},
                "max_credits": {"type": "integer", "minimum": 1, "maximum": 100, "default": 100},
                "auto_rig": {"type": "boolean", "default": False,
                             "description": "CLI only. Rigging may spend up to max_credits a second time."},
                "capability": {"type": "string", "default": ""},
                "project_id": {"type": "integer"},
                "provider": {"type": "string", "enum": ["auto", "external", "custom_url"], "default": "auto"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_list_project_assets",
        "description": "Read the project's registered multimodal asset manifest (.genesis-studio/assets.json).",
        "inputSchema": {
            "type": "object",
            "required": ["project_dir"],
            "properties": {"project_dir": {"type": "string"}},
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_export_web",
        "description": (
            "Publish a Genesis game project or .gpkg as a zero-recompile static WebGPU web bundle "
            "(index.html + genesis_web_player.js/.wasm/.data + game .gpkg + serve.sh)."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["target", "out_dir"],
            "properties": {
                "target": {"type": "string", "description": "Project directory or .gpkg file"},
                "out_dir": {"type": "string", "description": "Destination web bundle directory"},
                "width": {"type": "integer"},
                "height": {"type": "integer"},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_bench_evaluate",
        "description": (
            "Run the 6-dimension Genesis-Bench automated playability evaluator (0-100 score + grade): "
            "Static/Contract, Boot Stability, Visual Richness, Input Responsiveness, Determinism/Reset, "
            "and optional 4-backend (gl/vulkan/metal/webgpu) rendering parity."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["target"],
            "properties": {
                "target": {"type": "string", "description": "Project directory or .gpkg file"},
                "backends": {
                    "type": "array",
                    "items": {"type": "string", "enum": ["metal", "gl", "vulkan", "webgpu"]},
                    "default": ["metal"],
                },
                "all_backends": {"type": "boolean", "default": False},
                "width": {"type": "integer", "default": 640},
                "height": {"type": "integer", "default": 360},
                "record_errors": {"type": "boolean", "default": False},
            },
            "additionalProperties": False,
        },
    },
    {
        "name": "genesis_debug_protocol",
        "description": (
            "Interact with the persistent self-evolving Debug Protocol: inspect rules, run proactive "
            "pre-execution checks, diagnose error messages, record verified fixes (auto-promoting recurring "
            "patterns into reusable rules), or reset to seed."
        ),
        "inputSchema": {
            "type": "object",
            "required": ["action"],
            "properties": {
                "action": {"type": "string", "enum": ["inspect", "proactive", "diagnose", "record", "reset"]},
                "project_dir": {"type": "string"},
                "errors": {"type": "array", "items": {"type": "string"}},
                "fix_note": {"type": "string"},
                "protocol_file": {"type": "string"},
            },
            "additionalProperties": False,
        },
    },
]


class GenesisMcpServer:
    def __init__(self, player_bin: Path = PLAYER_BIN):
        self.player_bin = player_bin
        self.sessions: Dict[str, subprocess.Popen] = {}
        self._rpc_seq = 0

    def shutdown(self) -> None:
        for sid in list(self.sessions.keys()):
            self._close_session(sid)

    def _close_session(self, sid: str) -> Dict[str, Any]:
        proc = self.sessions.pop(sid, None)
        if not proc:
            return {"ok": True, "already_closed": True}
        with proc:
            try:
                if proc.poll() is None:
                    self._send_ipc(proc, {"op": "close"})
                    proc.wait(timeout=5)
            except Exception:
                proc.kill()
        return {"ok": True, "session_id": sid}

    def _send_ipc(self, proc: subprocess.Popen, payload: Dict[str, Any]) -> Dict[str, Any]:
        assert proc.stdin and proc.stdout
        self._rpc_seq += 1
        payload = dict(payload)
        payload["id"] = self._rpc_seq
        # An infinite loop in a Lua hook must not hang the editor (including close).
        op = payload["op"]
        timer = threading.Timer(5 if op == "close" else 60, proc.kill)
        timer.start()
        try:
            proc.stdin.write(json.dumps(payload) + "\n")
            proc.stdin.flush()
            line = proc.stdout.readline()
            if not line:
                cause = "timed out" if timer.finished.is_set() else "closed unexpectedly"
                return {"ok": False, "error": f"genesis_player IPC {cause} during {op}"}
            return json.loads(line)
        except (OSError, ValueError) as exc:
            return {"ok": False, "error": f"genesis_player IPC {op}: {exc}"}
        finally:
            timer.cancel()

    def call_tool(self, name: str, args: Dict[str, Any]) -> Dict[str, Any]:
        if name in genesis_editor_mcp.OPS:
            return genesis_editor_mcp.call(name, args)
        if name == "genesis_get_api_schema":
            out_dir = args.get("out_dir")
            if out_dir:
                proc = subprocess.run(
                    [sys.executable, str(CLI_PY), "export-api", "--player", str(self.player_bin), "--out", out_dir],
                    capture_output=True,
                    text=True,
                )
                if proc.returncode != 0:
                    return {"ok": False, "error": proc.stderr or proc.stdout}
                schema = json.loads((Path(out_dir) / "api_schema.json").read_text(encoding="utf-8"))
            else:
                proc = subprocess.run(
                    [str(self.player_bin), "--dump-api-schema"],
                    capture_output=True,
                    text=True,
                )
                if proc.returncode != 0:
                    return {"ok": False, "error": proc.stderr}
                schema = json.loads(proc.stdout)
            tf = (args.get("type_filter") or "").lower()
            if tf:
                schema["types"] = {k: v for k, v in schema.get("types", {}).items() if tf in k.lower()}
            return {"ok": True, "type_count": len(schema.get("types", {})), "schema": schema}

        if name == "genesis_get_scene_schema":
            import studio_component_schema
            return {"ok": True, "schema": studio_component_schema.reference(compact=args.get("compact", False))}

        if name == "genesis_list_templates":
            return {"ok": True, **game_catalog.CATALOG}

        if name == "genesis_init_project":
            try:
                modules = game_catalog.selected(args.get("modules", []))
            except ValueError as exc:
                return {"ok": False, "error": str(exc)}
            cmd = [
                sys.executable,
                str(CLI_PY),
                "init",
                args["dir"],
                "--name",
                args.get("name", "GenesisGame"),
                "--archetype",
                args.get("archetype", "3d_physics_arcade"),
                "--lang",
                args.get("lang", "lua"),
            ]
            for module in modules:
                cmd.extend(["--module", module])
            proc = subprocess.run(cmd, capture_output=True, text=True)
            return {"ok": proc.returncode == 0, "dir": args["dir"], "output": (proc.stdout + proc.stderr).strip()}

        if name == "genesis_validate_project":
            cmd = [
                sys.executable,
                str(CLI_PY),
                "validate",
                args["target"],
                "--player",
                str(self.player_bin),
                "--json",
            ]
            if args.get("assets"):
                cmd.extend(["--assets", args["assets"]])
            proc = subprocess.run(cmd, capture_output=True, text=True)
            try:
                return json.loads(proc.stdout)
            except Exception:
                return {"ok": False, "error": (proc.stderr or proc.stdout).strip()}

        if name == "genesis_pack_gpkg":
            cmd = [sys.executable, str(CLI_PY), "pack", args["project"]]
            if args.get("output"):
                cmd.extend(["-o", args["output"]])
            proc = subprocess.run(cmd, capture_output=True, text=True)
            out_path = args.get("output") or str(Path(args["project"]).resolve() / f"{Path(args['project']).resolve().name}.gpkg")
            return {
                "ok": proc.returncode == 0,
                "package_path": out_path,
                "output": (proc.stdout + proc.stderr).strip(),
            }

        if name == "genesis_playtest_open":
            if len(self.sessions) >= MAX_SESSIONS:
                return {"ok": False, "error": f"max concurrent playtest sessions ({MAX_SESSIONS}) reached"}
            backend = args.get("backend", "metal")
            # A standalone package can supply its own empty resource directory.
            root = Path(args.get("asset_root") or "")
            isolated = root.is_absolute() and root.is_dir() and Path(args.get("package") or "").is_absolute()
            proc = subprocess.Popen(
                [str(Path(self.player_bin).resolve() if isolated else self.player_bin), "--playtest-ipc", "--backend", backend],
                cwd=root if isolated else None,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                # Script errors are in the IPC response. Unread logs can fill a pipe mid-frame.
                stderr=subprocess.DEVNULL,
                text=True,
            )
            open_req = {"op": "open", **args}
            resp = self._send_ipc(proc, open_req)
            if not resp.get("ok"):
                with proc:
                    proc.kill()
                return resp
            sid = f"pt_{uuid.uuid4().hex[:10]}"
            self.sessions[sid] = proc
            resp["session_id"] = sid
            return resp

        if name in ("genesis_playtest_act", "genesis_playtest_inspect", "genesis_playtest_capture", "genesis_playtest_close"):
            sid = args.get("session_id", "")
            if name == "genesis_playtest_close":
                return self._close_session(sid)
            proc = self.sessions.get(sid)
            if not proc or proc.poll() is not None:
                self._close_session(sid)
                return {"ok": False, "error": f"unknown or exited session_id: {sid}"}
            if name == "genesis_playtest_act":
                return self._send_ipc(proc, {"op": "act", "actions": args.get("actions", [])})
            if name == "genesis_playtest_inspect":
                return self._send_ipc(proc, {"op": "inspect"})
            if name == "genesis_playtest_capture":
                op = "captureFrame" if args.get("frame") else "capture"
                req: Dict[str, Any] = {"op": op}
                if args.get("path"):
                    req["path"] = args["path"]
                if args.get("frame"):
                    req["frame"] = int(args["frame"])
                if args.get("model_assets"):
                    req["model_assets"] = args["model_assets"]
                return self._send_ipc(proc, req)

        if name == "genesis_generate_image":
            return asset_hub.generate_image(
                prompt=args["prompt"],
                out_path=Path(args["out_path"]),
                width=int(args.get("width", 256)),
                height=int(args.get("height", 256)),
                kind=args.get("kind", "sprite"),
                frames=int(args.get("frames", 1)),
                remove_bg=bool(args.get("remove_bg", True)),
                provider=args.get("provider", "auto"),
                project_dir=Path(args["project_dir"]) if args.get("project_dir") else None,
                capability=args.get("capability", ""),
                max_credits=args.get("max_credits", 30),
            )

        if name == "genesis_process_spritesheet":
            mode = args["mode"]
            if mode == "remove_bg":
                return asset_hub.remove_background(Path(args["src_path"]), Path(args["out_path"]))
            if mode == "grid_split":
                return asset_hub.split_sprite_grid(
                    Path(args["src_path"]),
                    Path(args["out_path"]),
                    cols=int(args.get("cols", 4)),
                    rows=int(args.get("rows", 1)),
                    remove_bg=bool(args.get("remove_bg", False)),
                )
            if mode == "video_to_sheet":
                return asset_hub.extract_video_to_spritesheet(
                    Path(args["src_path"]),
                    Path(args["out_path"]),
                    frame_count=int(args.get("frame_count", 6)),
                    frame_size=int(args.get("frame_size", 128)),
                    do_remove_bg=bool(args.get("remove_bg", True)),
                )
            return {"ok": False, "error": f"unknown mode: {mode}"}

        if name == "genesis_generate_tilemap":
            expand_info = None
            if args.get("src_3x3_png") and args.get("out_7x7_png"):
                expand_info = asset_hub.expand_tileset_3x3_to_7x7(
                    Path(args["src_3x3_png"]),
                    Path(args["out_7x7_png"]),
                    tile_size=int(args.get("tile_size", 32)),
                )
            res = asset_hub.generate_tilemap_from_ascii(
                ascii_rows=args["ascii_rows"],
                out_json=Path(args["out_json"]),
                tileset_texture=args["tileset_texture"],
                tile_size=int(args.get("tile_size", 32)),
                solid_chars=args.get("solid_chars", "#="),
                project_dir=Path(args["project_dir"]) if args.get("project_dir") else None,
            )
            if expand_info:
                res["tileset_7x7"] = expand_info
            return res

        if name == "genesis_generate_audio":
            return asset_hub.generate_audio(
                out_wav=Path(args["out_wav"]),
                audio_type=args.get("audio_type", "sfx"),
                preset=args.get("preset", "coin"),
                abc_notation=args.get("abc_notation", ""),
                tempo=float(args.get("tempo", 128)),
                pitch_scale=float(args.get("pitch_scale", 1.0)),
                project_dir=Path(args["project_dir"]) if args.get("project_dir") else None,
            )

        if name == "genesis_search_assets":
            return asset_hub.search_builtin_assets(
                query=args.get("query", ""),
                media_type=args.get("media_type", "all"),
                copy_to_project=Path(args["copy_to_project"]) if args.get("copy_to_project") else None,
            )

        if name == "genesis_generate_3d_asset":
            return asset_hub.generate_3d_asset(
                prompt=args["prompt"],
                out_glb=Path(args["out_glb"]),
                project_dir=Path(args["project_dir"]) if args.get("project_dir") else None,
                image_path=Path(args["image_path"]) if args.get("image_path") else None,
                face_limit=int(args.get("face_limit", 40000)),
                max_credits=args.get("max_credits", 100),
                auto_rig=args.get("auto_rig", False),
                capability=args.get("capability", ""),
                project_id=int(args["project_id"]) if args.get("project_id") is not None else None,
                provider=args.get("provider", "auto"),
            )

        if name == "genesis_list_project_assets":
            return asset_hub.list_project_assets(Path(args["project_dir"]))

        if name == "genesis_export_web":
            return genesis_cli.export_web_bundle(
                target=Path(args["target"]),
                out_dir=Path(args["out_dir"]),
                width=args.get("width"),
                height=args.get("height"),
            )

        if name == "genesis_bench_evaluate":
            backends = (
                ["gl", "vulkan", "metal", "webgpu"]
                if args.get("all_backends")
                else (args.get("backends") or ["metal"])
            )
            return genesis_bench.evaluate_project(
                target=Path(args["target"]),
                backends=backends,
                width=int(args.get("width", 640)),
                height=int(args.get("height", 360)),
                record_to_protocol=bool(args.get("record_errors", False)),
            )

        if name == "genesis_debug_protocol":
            pfile = Path(args["protocol_file"]) if args.get("protocol_file") else None
            proto = genesis_bench.DebugProtocol(pfile)
            action = args["action"]
            if action == "inspect":
                return {"ok": True, "protocol": proto.data, "protocol_path": str(proto.path)}
            if action == "reset":
                return {"ok": True, "protocol": proto.reset_to_seed(), "protocol_path": str(proto.path)}
            if action == "proactive":
                if not args.get("project_dir"):
                    return {"ok": False, "error": "project_dir is required for proactive action"}
                return proto.validate_proactive(Path(args["project_dir"]).resolve())
            if action == "diagnose":
                return {"ok": True, "diagnostics": proto.diagnose(args.get("errors") or [])}
            if action == "record":
                return proto.record_session(
                    project_name=Path(args.get("project_dir") or "unnamed").name,
                    errors=args.get("errors") or [],
                    fixed=True,
                    fix_note=args.get("fix_note", ""),
                )
            return {"ok": False, "error": f"unknown protocol action: {action}"}

        return {"ok": False, "error": f"unknown tool: {name}"}

    def handle_request(self, msg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        method = msg.get("method")
        req_id = msg.get("id")
        params = msg.get("params") or {}

        if method == "notifications/initialized" or req_id is None:
            return None

        if method == "initialize":
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "protocolVersion": "2024-11-05",
                    "capabilities": {"tools": {}},
                    "serverInfo": {"name": "genesis-render-studio", "version": "0.1.0"},
                },
            }
        if method == "ping":
            return {"jsonrpc": "2.0", "id": req_id, "result": {}}
        if method == "tools/list":
            return {"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}}
        if method == "tools/call":
            tname = params.get("name", "")
            targs = params.get("arguments") or {}
            res = self.call_tool(tname, targs)
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "content": [{"type": "text", "text": json.dumps(res, ensure_ascii=False)}],
                    "isError": not bool(res.get("ok", False)),
                },
            }
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "error": {"code": -32601, "message": f"Method not found: {method}"},
        }

    def serve_stdio(self) -> int:
        try:
            for raw_line in sys.stdin:
                line = raw_line.strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                except json.JSONDecodeError as exc:
                    err = {
                        "jsonrpc": "2.0",
                        "id": None,
                        "error": {"code": -32700, "message": f"Parse error: {exc}"},
                    }
                    sys.stdout.write(json.dumps(err) + "\n")
                    sys.stdout.flush()
                    continue
                resp = self.handle_request(msg)
                if resp is not None:
                    sys.stdout.write(json.dumps(resp, ensure_ascii=False) + "\n")
                    sys.stdout.flush()
        finally:
            self.shutdown()
        return 0


if __name__ == "__main__":
    sys.exit(GenesisMcpServer().serve_stdio())
