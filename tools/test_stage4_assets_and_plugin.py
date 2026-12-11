#!/usr/bin/env python3
"""
End-to-end verification for Stage 4:
  1. genesis_asset_hub: 2D sprite generation + border flood-fill bg removal +
     3x3 -> 7x7 47-tile Blob expansion + ASCII tilemap + ABC BGM & 12 SFX WAV synthesis +
     builtin asset discovery.
  2. 16-tool MCP server: init `2d_platformer` (with real generated sprites, 47-tile blob map,
     SFX/BGM, screen shake/floating text) -> validate -> playtest across ALL 4 backends
     (gl, vulkan, metal, webgpu) -> semantic click Start -> move & collect coin -> verify
     score/storage/non-blank capture -> 4-backend pixel-parity check -> pack .gpkg & replay!
  3. OhMyGame native plugin validation: check plugin.json against plugin-2.json schema rules
     and verify index.mjs syntax with `node --check`.
"""

import json
import re
import shutil
import subprocess
import sys
import tempfile
import wave
from pathlib import Path
from typing import Dict, Tuple

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "tools"))
import genesis_asset_hub as hub  # noqa: E402
from test_stage2_cli_and_ipc import compare_rgba, decode_png_rgba  # noqa: E402
from test_stage3_mcp_and_templates import McpClient  # noqa: E402


def verify_ohmygame_plugin() -> None:
    pdir = REPO_ROOT / "integrations" / "ohmygame-plugin"
    manifest = json.loads((pdir / "plugin.json").read_text(encoding="utf-8"))
    # Required plugin-2.json fields and regex constraints
    assert re.match(r"^[a-z0-9]+(?:-[a-z0-9]+)*/[a-z0-9]+(?:-[a-z0-9]+)*$", manifest["id"])
    assert manifest["engines"]["ohmygame-api"] == ">=2.3.0"
    assert (pdir / manifest["entrypoints"]["native"]).is_file()
    assert (pdir / manifest["contributes"]["skills"]).is_dir()
    for t in manifest["contributes"]["tools"]:
        assert (pdir / t["input"]).is_file()
        json.loads((pdir / t["input"]).read_text(encoding="utf-8"))
    pt = manifest["contributes"]["projectTypes"][0]
    assert pt["preview"] == "native"
    assert set(pt["gameUse"]["operations"]) == {"inspect", "act", "capture", "captureFrame"}

    node_bin = shutil.which("node")
    if node_bin:
        subprocess.run([node_bin, "--check", str(pdir / "index.mjs")], check=True)
    print("[PASS] OhMyGame plugin.json contract & index.mjs syntax verified")


def main() -> int:
    verify_ohmygame_plugin()
    tmp = Path(tempfile.mkdtemp(prefix="genesis_stage4_"))
    client = McpClient()
    try:
        # 1. Verify MCP exposes all 16 tools
        client.request(
            "initialize",
            {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "stage4-test", "version": "1.0"}},
        )
        client.notify("notifications/initialized")
        tools = client.request("tools/list")["result"]["tools"]
        names = {t["name"] for t in tools}
        assert len(tools) >= 16, f"expected >= 16 MCP tools, got {len(tools)}: {sorted(names)}"
        for req_t in (
            "genesis_generate_image",
            "genesis_process_spritesheet",
            "genesis_generate_tilemap",
            "genesis_generate_audio",
            "genesis_search_assets",
            "genesis_generate_3d_asset",
            "genesis_list_project_assets",
        ):
            assert req_t in names, req_t
        print(f"[PASS] MCP tools/list exposes all {len(tools)} studio tools")

        # 2. Direct multimodal asset tools via MCP
        sprite_png = tmp / "hero.png"
        img_res = client.call_tool(
            "genesis_generate_image",
            {
                "prompt": "cyber neon knight side view",
                "out_path": str(sprite_png),
                "project_dir": str(tmp),
                "width": 256,
                "height": 64,
                "kind": "sprite",
                "frames": 4,
                "remove_bg": True,
            },
        )
        assert img_res["ok"] and img_res["transparent_ratio"] > 0.25, img_res
        arr = np.array(Image.open(sprite_png).convert("RGBA"))
        assert arr[0, 0, 3] == 0, "corner pixel must be transparent after bg removal"
        assert np.any(arr[:, :, 3] > 200), "sprite subject must remain opaque"

        split_dir = tmp / "hero_frames"
        split_res = client.call_tool(
            "genesis_process_spritesheet",
            {"mode": "grid_split", "src_path": str(sprite_png), "out_path": str(split_dir), "cols": 4, "rows": 1},
        )
        assert split_res["ok"] and split_res["frame_count"] == 4, split_res

        t3 = tmp / "tiles_3x3.png"
        t7 = tmp / "tiles_7x7.png"
        assert client.call_tool(
            "genesis_generate_image",
            {"prompt": "forest stone tiles", "out_path": str(t3), "width": 192, "height": 192, "kind": "tileset_3x3", "remove_bg": False},
        )["ok"]
        tm_res = client.call_tool(
            "genesis_generate_tilemap",
            {
                "ascii_rows": ["....C..", "..###..", "P.....G", "#######"],
                "out_json": str(tmp / "level.tilemap.json"),
                "tileset_texture": "textures/tiles_7x7.png",
                "src_3x3_png": str(t3),
                "out_7x7_png": str(t7),
                "tile_size": 32,
                "project_dir": str(tmp),
            },
        )
        assert tm_res["ok"] and tm_res["solid_tiles"] == 10 and tm_res["object_count"] == 3, tm_res
        assert Image.open(t7).size == (224, 224)

        bgm_wav = tmp / "bgm.wav"
        bgm_res = client.call_tool(
            "genesis_generate_audio",
            {"out_wav": str(bgm_wav), "audio_type": "bgm", "tempo": 140, "project_dir": str(tmp)},
        )
        assert bgm_res["ok"] and bgm_res["duration_sec"] > 1.0, bgm_res
        with wave.open(str(bgm_wav), "rb") as wf:
            assert wf.getnchannels() == 2 and wf.getframerate() == 44100 and wf.getnframes() > 44100

        sfx_wav = tmp / "laser.wav"
        sfx_res = client.call_tool(
            "genesis_generate_audio",
            {"out_wav": str(sfx_wav), "audio_type": "sfx", "preset": "laser", "project_dir": str(tmp)},
        )
        assert sfx_res["ok"] and sfx_res["duration_sec"] > 0.1, sfx_res

        search_res = client.call_tool("genesis_search_assets", {"query": "helmet", "media_type": "model"})
        assert search_res["ok"] and search_res["count"] >= 1, search_res

        reg = client.call_tool("genesis_list_project_assets", {"project_dir": str(tmp)})
        assert reg["ok"] and len(reg["assets"]) >= 4, reg
        print("[PASS] Multimodal Asset Hub (2D sprite+bg removal, grid split, 47-tile blob, ABC BGM + SFX, builtin search)")

        # 3. Full `2d_platformer` end-to-end across ALL 4 backends + pixel parity + .gpkg pack/replay
        plat_dir = tmp / "neon_platformer"
        assert client.call_tool(
            "genesis_init_project",
            {"dir": str(plat_dir), "name": "NeonPlatformer", "archetype": "2d_platformer"},
        )["ok"]
        val = client.call_tool("genesis_validate_project", {"target": str(plat_dir)})
        assert val["ok"] and val["errors"] == [], val

        gpkg = tmp / "neon_platformer.gpkg"
        packed = client.call_tool("genesis_pack_gpkg", {"project": str(plat_dir), "output": str(gpkg)})
        assert packed["ok"] and gpkg.is_file(), packed

        captures: Dict[str, Tuple[int, int, bytes]] = {}
        for be in ("gl", "vulkan", "metal", "webgpu"):
            opened = client.call_tool(
                "genesis_playtest_open",
                {"package": str(gpkg), "backend": be, "width": 640, "height": 360, "headless": True},
            )
            assert opened["ok"] and opened["snapshot"]["phase"] == "title", opened
            sid = opened["session_id"]

            # Start adventure via semantic click_button, run right to collect coin on ground!
            act = client.call_tool(
                "genesis_playtest_act",
                {
                    "session_id": sid,
                    "actions": [
                        {"type": "click_button", "id": "start"},
                        {"type": "wait", "frames": 8},
                        {"type": "press", "key": "d", "frames": 38},
                    ],
                },
            )
            assert act["ok"] and act["script_errors"] == [], act
            ins = client.call_tool("genesis_playtest_inspect", {"session_id": sid})
            snap = ins["snapshot"]
            assert snap["phase"] == "play" and snap["score"] >= 10 and snap["px"] > 140, f"{be}: {snap}"

            cpath = tmp / f"platformer_{be}.png"
            cap = client.call_tool("genesis_playtest_capture", {"session_id": sid, "path": str(cpath)})
            assert cap["ok"] and not cap["is_blank"] and cap["mean_luminance"] > 0.04, cap
            captures[be] = decode_png_rgba(cpath)
            assert client.call_tool("genesis_playtest_close", {"session_id": sid})["ok"]
            print(f"[PASS] 2d_platformer .gpkg playtest ({be}): score={snap['score']} px={snap['px']:.1f} lum={cap['mean_luminance']:.4f}")

        names_be = list(captures.keys())
        for i in range(len(names_be)):
            for j in range(i + 1, len(names_be)):
                a, b = names_be[i], names_be[j]
                mean_diff, worst = compare_rgba(captures[a][2], captures[b][2])
                print(f"[PARITY] 2d_platformer {a} vs {b}: mean_diff={mean_diff:.3f}/255 worst={worst}")
                assert mean_diff <= 1.0 and worst <= 8

        print("ALL STAGE 4 MULTIMODAL ASSET HUB + 16-TOOL MCP + 4-BACKEND PLATFORMER + OHMYGAME PLUGIN CHECKS PASSED")
        return 0
    finally:
        client.close()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
