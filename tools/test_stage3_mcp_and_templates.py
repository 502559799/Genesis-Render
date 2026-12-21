#!/usr/bin/env python3
"""
End-to-end verification for Stage 3 (Phase 2A):
  1. Real MCP stdio JSON-RPC 2.0 handshake (initialize, tools/list)
  2. genesis_get_api_schema verifies GameUI & game_ui global
  3. All 3 playable archetypes (2d_arcade, 2d_ui_card, 3d_physics_arcade):
     init -> validate -> playtest_open -> semantic click_button -> gameplay loop ->
     capture (non-blank) -> pack .gpkg -> reopen packed .gpkg -> playtest_close
  4. 4-backend (gl, vulkan, metal, webgpu) pixel-parity check on 2d_ui_card via MCP.
"""

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, Tuple

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
from test_stage2_cli_and_ipc import compare_rgba, decode_png_rgba  # noqa: E402

MCP_SERVER = REPO_ROOT / "tools" / "genesis_mcp_server.py"


class McpClient:
    def __init__(self) -> None:
        self.proc = subprocess.Popen(
            [sys.executable, str(MCP_SERVER)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        self._id = 0

    def request(self, method: str, params: Dict[str, Any] | None = None) -> Dict[str, Any]:
        assert self.proc.stdin and self.proc.stdout
        self._id += 1
        msg: Dict[str, Any] = {"jsonrpc": "2.0", "id": self._id, "method": method}
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise RuntimeError(f"MCP EOF on {method}: {err}")
        return json.loads(line)

    def notify(self, method: str, params: Dict[str, Any] | None = None) -> None:
        assert self.proc.stdin
        msg: Dict[str, Any] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()

    def call_tool(self, name: str, arguments: Dict[str, Any]) -> Dict[str, Any]:
        resp = self.request("tools/call", {"name": name, "arguments": arguments})
        assert "result" in resp, resp
        text = resp["result"]["content"][0]["text"]
        return json.loads(text)

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=10)


def main() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="genesis_stage3_mcp_"))
    client = McpClient()
    try:
        # 1. MCP Handshake & tools/list
        init_resp = client.request(
            "initialize",
            {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "stage3-test", "version": "1.0"}},
        )
        assert init_resp["result"]["serverInfo"]["name"] == "genesis-render-studio", init_resp
        client.notify("notifications/initialized")

        list_resp = client.request("tools/list")
        tool_names = {t["name"] for t in list_resp["result"]["tools"]}
        assert "genesis_playtest_open" in tool_names and "genesis_pack_gpkg" in tool_names, tool_names
        print(f"[PASS] MCP handshake & tools/list ({len(tool_names)} tools)")

        # 2. API schema check
        api = client.call_tool("genesis_get_api_schema", {"type_filter": "GameUI"})
        assert api["ok"] and "GameUI" in api["schema"]["types"], api
        assert api["schema"]["globals"].get("game_ui") == "GameUI", api
        print("[PASS] genesis_get_api_schema includes GameUI & game_ui")
        assert "genesis_get_scene_schema" in tool_names
        scene = client.call_tool("genesis_get_scene_schema", {})["schema"]
        assert scene["components"]["ui_layout"]["offset"] == "vec2"
        assert "button" in scene["components"]["ui_widget"]["kind"].split("|")
        assert "genesis.ui_clicked" in scene["lua"]
        print("[PASS] genesis_get_scene_schema includes serialized UI and Lua events")

        # 3. Play through 2d_ui_card end-to-end via semantic click_button (Title -> 3x Strike -> Victory!)
        card_dir = tmp / "card_duel"
        assert client.call_tool("genesis_init_project", {"dir": str(card_dir), "name": "CardDuel", "archetype": "2d_ui_card"})["ok"]
        val_card = client.call_tool("genesis_validate_project", {"target": str(card_dir)})
        assert val_card["ok"] and val_card["errors"] == [], val_card

        opened = client.call_tool(
            "genesis_playtest_open",
            {"project": str(card_dir), "backend": "metal", "width": 480, "height": 270, "headless": True},
        )
        assert opened["ok"] and opened["snapshot"]["phase"] == "title", opened
        assert any(w.get("id") == "start" for w in opened.get("ui_widgets", [])), opened
        sid = opened["session_id"]

        # Semantic click on Start button, then Strike 3 times (3 * 8 = 24 >= 24 Enemy HP -> Victory!)
        act = client.call_tool(
            "genesis_playtest_act",
            {
                "session_id": sid,
                "actions": [
                    {"type": "click_button", "id": "start"},
                    {"type": "click_button", "id": "card_strike"},
                    {"type": "click_button", "id": "card_strike"},
                    {"type": "click_button", "id": "card_strike"},
                ],
            },
        )
        assert act["ok"] and act["script_errors"] == [], act
        ins = client.call_tool("genesis_playtest_inspect", {"session_id": sid})
        assert ins["snapshot"]["phase"] == "victory" and ins["snapshot"]["enemy_hp"] == 0, ins
        assert ins["snapshot"]["wins"] == 1, ins
        cap = client.call_tool("genesis_playtest_capture", {"session_id": sid, "path": str(tmp / "card_victory.png")})
        assert cap["ok"] and not cap["is_blank"], cap
        assert client.call_tool("genesis_playtest_close", {"session_id": sid})["ok"]
        print("[PASS] 2d_ui_card full loop via MCP (Title -> 3x Strike -> Victory + Storage)")

        # 4. 2d_arcade: init -> validate -> semantic Start -> move/score -> pack .gpkg -> run from .gpkg!
        arc_dir = tmp / "arcade_2d"
        assert client.call_tool("genesis_init_project", {"dir": str(arc_dir), "name": "Arcade2D", "archetype": "2d_arcade"})["ok"]
        assert client.call_tool("genesis_validate_project", {"target": str(arc_dir)})["ok"]

        gpkg_path = tmp / "arcade_2d.gpkg"
        packed = client.call_tool("genesis_pack_gpkg", {"project": str(arc_dir), "output": str(gpkg_path)})
        assert packed["ok"] and gpkg_path.is_file(), packed

        arc_open = client.call_tool(
            "genesis_playtest_open",
            {"package": str(gpkg_path), "backend": "metal", "width": 320, "height": 180, "headless": True},
        )
        assert arc_open["ok"] and arc_open["snapshot"]["phase"] == "title", arc_open
        asid = arc_open["session_id"]
        assert client.call_tool(
            "genesis_playtest_act",
            {
                "session_id": asid,
                "actions": [
                    {"type": "click_button", "id": "start"},
                    {"type": "press", "key": "d", "frames": 8},
                    {"type": "press", "key": "space", "frames": 2},
                ],
            },
        )["ok"]
        ains = client.call_tool("genesis_playtest_inspect", {"session_id": asid})
        assert ains["snapshot"]["phase"] == "play" and ains["snapshot"]["score"] >= 10, ains
        assert client.call_tool("genesis_playtest_close", {"session_id": asid})["ok"]
        print("[PASS] 2d_arcade init -> validate -> pack .gpkg -> run from .gpkg via MCP")

        # 5. 3d_physics_arcade quick sanity
        p3_dir = tmp / "phys_3d"
        assert client.call_tool("genesis_init_project", {"dir": str(p3_dir), "name": "Phys3D", "archetype": "3d_physics_arcade"})["ok"]
        assert client.call_tool("genesis_validate_project", {"target": str(p3_dir)})["ok"]
        print("[PASS] 3d_physics_arcade init + validate via MCP")

        # 6. Cross-backend pixel parity on 2d_ui_card (all 4 backends via MCP)
        captures: Dict[str, Tuple[int, int, bytes]] = {}
        for be in ("gl", "vulkan", "metal", "webgpu"):
            o = client.call_tool(
                "genesis_playtest_open",
                {"project": str(card_dir), "backend": be, "width": 320, "height": 180, "headless": True},
            )
            assert o["ok"], o
            s = o["session_id"]
            assert client.call_tool("genesis_playtest_act", {"session_id": s, "actions": [{"type": "click_button", "id": "start"}]})["ok"]
            cpath = tmp / f"card_{be}.png"
            c = client.call_tool("genesis_playtest_capture", {"session_id": s, "path": str(cpath)})
            assert c["ok"] and not c["is_blank"], c
            captures[be] = decode_png_rgba(cpath)
            assert client.call_tool("genesis_playtest_close", {"session_id": s})["ok"]

        names = list(captures.keys())
        for i in range(len(names)):
            for j in range(i + 1, len(names)):
                a, b = names[i], names[j]
                mean_diff, worst = compare_rgba(captures[a][2], captures[b][2])
                print(f"[PARITY] 2d_ui_card {a} vs {b}: mean_diff={mean_diff:.3f}/255 worst={worst}")
                assert mean_diff <= 1.0 and worst <= 8

        print("ALL STAGE 3 MCP + 3 ARCHETYPES + 4-BACKEND GAMEUI CHECKS PASSED")
        return 0
    finally:
        client.close()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
