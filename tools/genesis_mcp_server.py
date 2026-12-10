#!/usr/bin/env python3
"""
Genesis Render - Standard MCP (Model Context Protocol) Studio Server (stdio JSON-RPC 2.0)

Exposes Genesis-Render's authoritative API schema, project scaffolding, Seed Debug Protocol
static validator, headless 4-backend playtest driver (with semantic GameUI button clicking),
and .gpkg packager to external Coding Agents (Codex, Claude Code, Cursor, OpenCode, OhMyGame).

Zero external Python dependencies (stdlib only).

Example client registration:
  codex mcp add genesis-render -- python3 /abs/path/to/tools/genesis_mcp_server.py
  claude mcp add genesis-render -- python3 /abs/path/to/tools/genesis_mcp_server.py
"""

import json
import subprocess
import sys
import uuid
from pathlib import Path
from typing import Any, Dict, List, Optional


REPO_ROOT = Path(__file__).resolve().parent.parent
PLAYER_BIN = REPO_ROOT / "build" / "bin" / "genesis_player"
CLI_PY = REPO_ROOT / "tools" / "genesis_cli.py"
MAX_SESSIONS = 4


TOOLS: List[Dict[str, Any]] = [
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
                    "enum": ["2d_arcade", "2d_ui_card", "3d_physics_arcade"],
                    "default": "3d_physics_arcade",
                },
                "lang": {"type": "string", "enum": ["lua", "js"], "default": "lua"},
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
            "Returns session_id plus initial runtime inspection (entities, ui_widgets, __GENESIS_PLAYTEST__.snapshot)."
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
            "(press, key_down, key_up, move, click, click_button, wheel, text, wait, bridge)."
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
        proc.stdin.write(json.dumps(payload) + "\n")
        proc.stdin.flush()
        line = proc.stdout.readline()
        if not line:
            stderr_tail = proc.stderr.read()[-1000:] if proc.stderr else ""
            return {"ok": False, "error": f"genesis_player IPC closed unexpectedly: {stderr_tail}"}
        return json.loads(line)

    def call_tool(self, name: str, args: Dict[str, Any]) -> Dict[str, Any]:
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

        if name == "genesis_init_project":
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
            proc = subprocess.Popen(
                [str(self.player_bin), "--playtest-ipc", "--backend", backend],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            open_req = {"op": "open", **args}
            resp = self._send_ipc(proc, open_req)
            if not resp.get("ok"):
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
                self.sessions.pop(sid, None)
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
                return self._send_ipc(proc, req)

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
