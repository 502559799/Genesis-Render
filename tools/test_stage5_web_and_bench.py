#!/usr/bin/env python3
"""
Stage 5 End-to-End Verification:
  1. Generic Emscripten/WebGPU .gpkg Browser Player artifacts (`genesis_web_player.{html,js,wasm,data}`)
     and zero-recompile `export-web` static bundle generation.
  2. 19-tool MCP stdio server (`genesis_export_web`, `genesis_bench_evaluate`, `genesis_debug_protocol`).
  3. Self-Evolving Debug Protocol: proactive detection of intentional bugs (`CommandBuffer.new` in
     `tick()`, sandbox violations, missing assets), reactive diagnosis, and automatic rule promotion.
  4. Genesis-Bench 6-dimension automated playability suite across all 4 archetypes
     (`2d_arcade`, `2d_platformer`, `2d_ui_card`, `3d_physics_arcade`) with full 4-backend
     (OpenGL, Vulkan, Metal, WebGPU) cross-backend rendering parity.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
MCP_SERVER = REPO_ROOT / "tools" / "genesis_mcp_server.py"
CLI_PY = REPO_ROOT / "tools" / "genesis_cli.py"
BENCH_PY = REPO_ROOT / "tools" / "genesis_bench.py"
PACK_PY = REPO_ROOT / "tools" / "genesis_pack.py"
WEB_BIN = REPO_ROOT / "build-web" / "bin"


class McpClient:
    def __init__(self) -> None:
        self.proc = subprocess.Popen(
            [sys.executable, str(MCP_SERVER)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self._id = 0

    def request(self, method: str, params: dict | None = None) -> dict:
        self._id += 1
        msg = {"jsonrpc": "2.0", "id": self._id, "method": method, "params": params or {}}
        assert self.proc.stdin and self.proc.stdout
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            err = self.proc.stderr.read() if self.proc.stderr else ""
            raise RuntimeError(f"MCP EOF on {method}: {err}")
        return json.loads(line)

    def call_tool(self, name: str, arguments: dict) -> dict:
        resp = self.request("tools/call", {"name": name, "arguments": arguments})
        return json.loads(resp["result"]["content"][0]["text"])

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=5)


def check_webgpu_player_artifacts() -> None:
    wasm = WEB_BIN / "genesis_web_player.wasm"
    js = WEB_BIN / "genesis_web_player.js"
    html = WEB_BIN / "genesis_web_player.html"
    data = WEB_BIN / "genesis_web_player.data"
    for p in (wasm, js, html, data):
        assert p.is_file() and p.stat().st_size > 0, f"missing WebGPU player artifact: {p}"
    assert wasm.read_bytes()[:4] == b"\x00asm", "genesis_web_player.wasm lacks WASM magic header"
    js_text = js.read_text(encoding="utf-8", errors="ignore")
    assert "genesis_web_load_package" in js_text, "genesis_web_load_package export missing in JS glue"
    html_text = html.read_text(encoding="utf-8")
    assert "GENESIS_DEFAULT_PACKAGE" in html_text and "genesis_web_load_package" in html_text
    print(
        f"[PASS] Generic WebGPU .gpkg Player artifacts verified "
        f"(wasm={wasm.stat().st_size // 1024}KB, data={data.stat().st_size // 1024}KB)"
    )


def main() -> int:
    check_webgpu_player_artifacts()

    with tempfile.TemporaryDirectory(prefix="genesis_stage5_") as tmp:
        tmp_dir = Path(tmp)
        proto_file = tmp_dir / "debug_protocol.json"

        client = McpClient()
        try:
            init = client.request("initialize", {"clientInfo": {"name": "stage5-test", "version": "1.0"}})
            assert "result" in init
            tools = client.request("tools/list")["result"]["tools"]
            names = {t["name"] for t in tools}
            assert len(tools) == 19, f"expected 19 MCP tools, got {len(tools)}: {sorted(names)}"
            for req in ("genesis_export_web", "genesis_bench_evaluate", "genesis_debug_protocol"):
                assert req in names, f"missing Stage 5 MCP tool: {req}"
            print(f"[PASS] MCP tools/list exposes all {len(tools)} studio tools")

            # 1. Scaffold all 4 playable archetypes
            archetypes = ["2d_arcade", "2d_platformer", "2d_ui_card", "3d_physics_arcade"]
            proj_dirs: dict[str, Path] = {}
            for arch in archetypes:
                pdir = tmp_dir / f"game_{arch}"
                res = client.call_tool("genesis_init_project", {
                    "dir": str(pdir),
                    "name": f"Bench_{arch}",
                    "archetype": arch,
                    "lang": "lua",
                })
                assert res.get("ok"), f"init {arch} failed: {res}"
                proj_dirs[arch] = pdir

            # 2. Zero-recompile WebGPU web export on 2d_platformer
            web_out = tmp_dir / "web_platformer"
            wres = client.call_tool("genesis_export_web", {
                "target": str(proj_dirs["2d_platformer"]),
                "out_dir": str(web_out),
            })
            assert wres.get("ok") and wres.get("runtime_bundled") is True, f"export-web failed: {wres}"
            for fname in ("index.html", "genesis_web_player.js", "genesis_web_player.wasm", "genesis_web_player.data", "serve.sh"):
                assert (web_out / fname).is_file(), f"missing web bundle file: {fname}"
            gpkg_path = Path(wres["gpkg"])
            assert gpkg_path.is_file()
            idx_html = (web_out / "index.html").read_text(encoding="utf-8")
            assert f'./{gpkg_path.name}' in idx_html, "index.html did not inject default .gpkg URL"
            vproc = subprocess.run([sys.executable, str(PACK_PY), "validate", str(gpkg_path)], capture_output=True, text=True)
            assert vproc.returncode == 0, f"exported .gpkg failed validation: {vproc.stderr or vproc.stdout}"
            print(
                f"[PASS] Zero-recompile WebGPU web bundle verified "
                f"({gpkg_path.name}={gpkg_path.stat().st_size // 1024}KB + runtime)"
            )

            # 3. Self-Evolving Debug Protocol: proactive checks, diagnosis & rule promotion
            pro_ok = client.call_tool("genesis_debug_protocol", {
                "action": "proactive",
                "project_dir": str(proj_dirs["2d_platformer"]),
                "protocol_file": str(proto_file),
            })
            assert pro_ok.get("ok"), f"clean platformer failed proactive protocol: {pro_ok}"

            # Create an intentionally buggy project to test proactive catching
            bad_dir = tmp_dir / "game_buggy"
            client.call_tool("genesis_init_project", {
                "dir": str(bad_dir), "name": "BuggyGame", "archetype": "2d_arcade", "lang": "lua",
            })
            bad_main = bad_dir / "scripts" / "main.lua"
            bad_main.write_text(
                "function tick(dt, id)\n"
                "    local cb = CommandBuffer.new('leak')\n"
                "    renderer:addCommandBuffer('after_post', cb)\n"
                "    os.execute('echo nope')\n"
                "    cb:drawTexture('textures/missing_sprite.png', 0, 0, 32, 32)\n"
                "end\n",
                encoding="utf-8",
            )
            pro_bad = client.call_tool("genesis_debug_protocol", {
                "action": "proactive",
                "project_dir": str(bad_dir),
                "protocol_file": str(proto_file),
            })
            assert not pro_bad.get("ok"), "proactive check failed to catch buggy script"
            failed_ids = {c["id"] for c in pro_bad.get("checks", []) if not c["ok"]}
            assert "NO_UNBOUNDED_CB_IN_TICK" in failed_ids, f"missed CB tick leak: {failed_ids}"
            assert "SANDBOX_REQUIRE_SAFETY" in failed_ids, f"missed sandbox violation: {failed_ids}"
            assert "ASSET_REFERENCE_CONSISTENCY" in failed_ids, f"missed missing asset: {failed_ids}"

            # Record same error pattern across 2 sessions -> triggers automatic rule promotion
            rec1 = client.call_tool("genesis_debug_protocol", {
                "action": "record",
                "project_dir": str(bad_dir),
                "errors": ["attempt to index a nil value (field 'Transform')"],
                "fix_note": "Guard entity(id) lookup and verify component exists before indexing.",
                "protocol_file": str(proto_file),
            })
            assert rec1.get("ok") and rec1["total_generalized_rules"] == 0
            rec2 = client.call_tool("genesis_debug_protocol", {
                "action": "record",
                "project_dir": str(proj_dirs["2d_arcade"]),
                "errors": ["attempt to index a nil value (global 'player')"],
                "fix_note": "Initialize state tables before tick().",
                "protocol_file": str(proto_file),
            })
            assert rec2.get("ok") and rec2["total_generalized_rules"] >= 1, f"expected rule promotion: {rec2}"
            assert proto_file.with_suffix(".md").is_file(), "auto-rendered debug_protocol.md missing"
            print(
                f"[PASS] Self-Evolving Debug Protocol verified "
                f"(proactive caught {sorted(failed_ids)}; promoted={rec2['promoted_rules'][0]['id']})"
            )

            # 4. Genesis-Bench 6-dimension automated playability suite across ALL 4 archetypes + 4 backends
            bench_results = []
            for arch in archetypes:
                bres = client.call_tool("genesis_bench_evaluate", {
                    "target": str(proj_dirs[arch]),
                    "all_backends": True,
                })
                bench_results.append(bres)
                assert bres.get("ok"), f"Genesis-Bench FAIL on {arch}: {json.dumps(bres, indent=2)}"
                assert bres["score"] >= 90, f"Genesis-Bench low score on {arch}: {bres['score']}/100"
                parity = bres["dimensions"]["backend_parity"]
                assert parity["passed"], f"4-backend parity failed on {arch}: {parity}"
                print(
                    f"[BENCH] {arch:18s}: {bres['score']:3d}/100 ({bres['grade']}) "
                    f"input_delta={bres['dimensions']['input_responsiveness']['visual_delta_mean_255']:.2f} "
                    f"4-backend worst_mean_diff={parity['worst_mean_diff_255']:.4f}/255"
                )

            # 5. Also benchmark user's real LLM-generated game if present
            neon_dir = Path("/private/tmp/my_neon_game")
            if (neon_dir / "genesis.project.json").is_file():
                nres = client.call_tool("genesis_bench_evaluate", {
                    "target": str(neon_dir),
                    "all_backends": True,
                })
                assert nres.get("ok"), f"Genesis-Bench FAIL on my_neon_game: {nres}"
                print(
                    f"[BENCH] {'my_neon_game':18s}: {nres['score']:3d}/100 ({nres['grade']}) "
                    f"4-backend worst_mean_diff={nres['dimensions']['backend_parity']['worst_mean_diff_255']:.4f}/255"
                )

            # 6. Verify CLI `genesis_bench.py suite` Markdown + JSON report export
            report_dir = tmp_dir / "bench_reports"
            sproc = subprocess.run(
                [sys.executable, str(BENCH_PY), "suite", str(proj_dirs["2d_arcade"]), str(proj_dirs["2d_platformer"]),
                 "--backends", "metal", "--out-dir", str(report_dir)],
                capture_output=True, text=True,
            )
            assert sproc.returncode == 0, f"bench suite failed: {sproc.stderr or sproc.stdout}"
            assert (report_dir / "bench_report.json").is_file() and (report_dir / "bench_report.md").is_file()
            print("[PASS] Genesis-Bench CLI suite JSON & Markdown report verified")
        finally:
            client.close()

    print("ALL STAGE 5 WEBGPU .GPKG PLAYER + ZERO-RECOMPILE WEB EXPORT + GENESIS-BENCH + DEBUG PROTOCOL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
