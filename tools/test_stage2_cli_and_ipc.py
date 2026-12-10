#!/usr/bin/env python3
"""
End-to-end verification for Stage 2 (Phase 1B):
  1. genesis_cli.py export-api -> api_schema.json + genesis.d.lua
  2. genesis_cli.py init + validate (valid pass & intentional error detection)
  3. genesis_player --playtest-ipc across all 4 backends (gl, vulkan, metal, webgpu):
     open -> inspect -> act -> inspect (state mutation + storage) -> capture (non-blank)
     -> reset -> close
  4. Cross-backend pixel-parity check on captured PNG frames across all 4 backends.
"""

import json
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path
from typing import Dict, List, Tuple


REPO_ROOT = Path(__file__).resolve().parent.parent
PLAYER_BIN = REPO_ROOT / "build" / "bin" / "genesis_player"
CLI_PY = REPO_ROOT / "tools" / "genesis_cli.py"


def decode_png_rgba(path: Path) -> Tuple[int, int, bytes]:
    """Minimal stdlib PNG RGBA8/RGB8 decoder for cross-backend pixel comparison."""
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"not a PNG: {path}"
    pos = 8
    width = height = bit_depth = color_type = 0
    idat = bytearray()
    while pos < len(data):
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        chunk = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            width, height, bit_depth, color_type, _, _, _ = struct.unpack(">IIBBBBB", chunk)
        elif ctype == b"IDAT":
            idat.extend(chunk)
        elif ctype == b"IEND":
            break
    assert bit_depth == 8 and color_type in (2, 6), f"unsupported PNG format: bd={bit_depth} ct={color_type}"
    bpp = 4 if color_type == 6 else 3
    raw = zlib.decompress(bytes(idat))
    stride = width * bpp
    recon = bytearray(height * stride)
    for y in range(height):
        ftype = raw[y * (stride + 1)]
        row_in = raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)]
        row_off = y * stride
        prev_off = (y - 1) * stride
        for x in range(stride):
            a = recon[row_off + x - bpp] if x >= bpp else 0
            b = recon[prev_off + x] if y > 0 else 0
            c = recon[prev_off + x - bpp] if (y > 0 and x >= bpp) else 0
            v = row_in[x]
            if ftype == 0:
                val = v
            elif ftype == 1:
                val = (v + a) & 0xFF
            elif ftype == 2:
                val = (v + b) & 0xFF
            elif ftype == 3:
                val = (v + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                val = (v + pr) & 0xFF
            else:
                raise ValueError(f"unknown PNG filter {ftype}")
            recon[row_off + x] = val
    if bpp == 4:
        return width, height, bytes(recon)
    rgba = bytearray(width * height * 4)
    for i in range(width * height):
        rgba[i * 4 : i * 4 + 3] = recon[i * 3 : i * 3 + 3]
        rgba[i * 4 + 3] = 255
    return width, height, bytes(rgba)


def compare_rgba(a: bytes, b: bytes) -> Tuple[float, int]:
    assert len(a) == len(b)
    total = 0
    worst = 0
    for x, y in zip(a, b):
        d = abs(x - y)
        total += d
        if d > worst:
            worst = d
    return total / len(a), worst


def rpc(proc: subprocess.Popen, payload: Dict) -> Dict:
    assert proc.stdin and proc.stdout
    proc.stdin.write(json.dumps(payload) + "\n")
    proc.stdin.flush()
    line = proc.stdout.readline()
    if not line:
        stderr_text = proc.stderr.read() if proc.stderr else ""
        raise RuntimeError(f"IPC EOF for {payload.get('op')}: {stderr_text}")
    return json.loads(line)


def main() -> int:
    assert PLAYER_BIN.is_file(), f"Missing {PLAYER_BIN}; build GenesisPlayer first"
    tmp = Path(tempfile.mkdtemp(prefix="genesis_stage2_e2e_"))
    try:
        # 1. export-api
        api_dir = tmp / "api"
        subprocess.run(
            [sys.executable, str(CLI_PY), "export-api", "--player", str(PLAYER_BIN), "--out", str(api_dir)],
            check=True,
        )
        schema = json.loads((api_dir / "api_schema.json").read_text(encoding="utf-8"))
        assert "Storage" in schema["types"]
        assert "RayHit" in schema["types"]
        assert "Contact" in schema["types"]
        assert "storage" in schema["globals"]
        assert (api_dir / "genesis.d.lua").is_file()
        assert (api_dir / "genesis.d.ts").is_file()
        dts_text = (api_dir / "genesis.d.ts").read_text(encoding="utf-8")
        assert "interface Storage {" in dts_text and "declare const physics: Physics;" in dts_text
        print(f"[PASS] export-api: {len(schema['types'])} reflected types exported (json + .d.lua + .d.ts)")

        # 2. init + validate (clean pass)
        proj_dir = tmp / "m0_demo"
        subprocess.run(
            [sys.executable, str(CLI_PY), "init", str(proj_dir), "--name", "Stage2M0"],
            check=True,
        )
        val_ok = subprocess.run(
            [
                sys.executable,
                str(CLI_PY),
                "validate",
                str(proj_dir),
                "--schema",
                str(api_dir / "api_schema.json"),
                "--json",
            ],
            capture_output=True,
            text=True,
            check=True,
        )
        vrep = json.loads(val_ok.stdout)
        assert vrep["ok"] is True and len(vrep["errors"]) == 0, vrep
        print("[PASS] validate (clean M0 project): 0 errors")

        # 3. validate catches hallucinated API & broken require/asset
        bad_dir = tmp / "m0_bad"
        shutil.copytree(proj_dir, bad_dir)
        (bad_dir / "scripts" / "main.lua").write_text(
            'local missing = require("lib.nope")\n'
            "function start(id)\n"
            "    physics:flyToMoon()\n"
            "end\n",
            encoding="utf-8",
        )
        val_bad = subprocess.run(
            [
                sys.executable,
                str(CLI_PY),
                "validate",
                str(bad_dir),
                "--schema",
                str(api_dir / "api_schema.json"),
                "--json",
            ],
            capture_output=True,
            text=True,
        )
        assert val_bad.returncode != 0, "validate should reject bad script"
        brep = json.loads(val_bad.stdout)
        err_blob = "\n".join(brep["errors"])
        assert "UNKNOWN_API" in err_blob and "flyToMoon" in err_blob, brep
        assert "REQUIRE_MISSING" in err_blob, brep
        print(f"[PASS] validate (negative test): caught {len(brep['errors'])} errors as expected")

        # 3b. JS M0 project scaffold + static validation (positive & negative)
        js_dir = tmp / "m0_js"
        subprocess.run(
            [sys.executable, str(CLI_PY), "init", str(js_dir), "--name", "Stage2JS", "--lang", "js"],
            check=True,
        )
        js_ok = subprocess.run(
            [
                sys.executable,
                str(CLI_PY),
                "validate",
                str(js_dir),
                "--schema",
                str(api_dir / "api_schema.json"),
                "--json",
            ],
            capture_output=True,
            text=True,
            check=True,
        )
        assert json.loads(js_ok.stdout)["ok"] is True, js_ok.stdout
        (js_dir / "scripts" / "main.js").write_text(
            'var m = require("./lib/does_not_exist");\n'
            "function start(id) { physics.flyToMoon(); }\n",
            encoding="utf-8",
        )
        js_bad = subprocess.run(
            [
                sys.executable,
                str(CLI_PY),
                "validate",
                str(js_dir),
                "--schema",
                str(api_dir / "api_schema.json"),
                "--json",
            ],
            capture_output=True,
            text=True,
        )
        assert js_bad.returncode != 0
        js_err = "\n".join(json.loads(js_bad.stdout)["errors"])
        assert "UNKNOWN_API" in js_err and "REQUIRE_MISSING" in js_err, js_err
        print("[PASS] validate (JS M0 positive + negative): passed")

        # 4. Playtest IPC across ALL 4 rendering backends + pixel-parity check
        backends = ["gl", "vulkan", "metal", "webgpu"]
        captures: Dict[str, Tuple[int, int, bytes]] = {}
        for be in backends:
            proc = subprocess.Popen(
                [str(PLAYER_BIN), "--playtest-ipc", "--backend", be],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            try:
                r_open = rpc(
                    proc,
                    {
                        "id": 1,
                        "op": "open",
                        "project": str(proj_dir),
                        "backend": be,
                        "width": 320,
                        "height": 180,
                        "headless": True,
                        "fixed_dt": 1.0 / 60.0,
                        "seed": 777,
                    },
                )
                assert r_open["ok"], f"open failed on {be}: {r_open}"
                assert r_open["script_errors"] == [], r_open
                assert r_open["snapshot"]["score"] == 0, r_open
                assert r_open["snapshot"]["seed"] == 777, r_open

                r_act = rpc(
                    proc,
                    {
                        "id": 2,
                        "op": "act",
                        "actions": [
                            {"type": "press", "key": "space", "frames": 2},
                            {"type": "press", "key": "space", "frames": 2},
                            {"type": "press", "key": "d", "frames": 10},
                            {"type": "wait", "frames": 4},
                        ],
                    },
                )
                assert r_act["ok"] and r_act["script_errors"] == [], r_act

                r_ins = rpc(proc, {"id": 3, "op": "inspect"})
                assert r_ins["ok"], r_ins
                snap = r_ins["snapshot"]
                assert snap["score"] == 20, f"{be} expected score 20, got {snap}"
                assert snap["jumps"] == 2, f"{be} expected jumps 2, got {snap}"
                assert snap["x"] > 0.25, f"{be} expected x > 0.25, got {snap}"
                assert snap["best"] >= 20, f"{be} expected storage best >= 20, got {snap}"

                png_path = tmp / f"capture_{be}.png"
                r_cap = rpc(proc, {"id": 4, "op": "capture", "path": str(png_path)})
                assert r_cap["ok"], r_cap
                assert not r_cap["is_blank"], f"{be} frame was blank: {r_cap}"
                assert r_cap["mean_luminance"] > 0.05, r_cap
                captures[be] = decode_png_rgba(png_path)

                r_rst = rpc(proc, {"id": 5, "op": "reset", "seed": 999})
                assert r_rst["ok"], r_rst
                assert r_rst["snapshot"]["score"] == 0 and r_rst["snapshot"]["seed"] == 999, r_rst

                r_close = rpc(proc, {"id": 6, "op": "close"})
                assert r_close["ok"], r_close
                proc.wait(timeout=10)
                assert proc.returncode == 0, f"{be} exit code {proc.returncode}"
                print(
                    f"[PASS] playtest-ipc ({be}): score={snap['score']} x={snap['x']:.3f} "
                    f"lum={r_cap['mean_luminance']:.4f} blank={r_cap['is_blank']}"
                )
            finally:
                if proc.poll() is None:
                    proc.kill()

        # Cross-backend pixel parity across all 6 backend pairs
        names = list(captures.keys())
        for i in range(len(names)):
            for j in range(i + 1, len(names)):
                a_name, b_name = names[i], names[j]
                aw, ah, argba = captures[a_name]
                bw, bh, brgba = captures[b_name]
                assert (aw, ah) == (bw, bh)
                mean_diff, worst = compare_rgba(argba, brgba)
                print(f"[PARITY] {a_name} vs {b_name}: mean_diff={mean_diff:.3f}/255 worst={worst}")
                assert mean_diff <= 1.0 and worst <= 8, f"parity mismatch {a_name} vs {b_name}"

        print("ALL STAGE 2 CLI + 4-BACKEND PLAYTEST IPC CHECKS PASSED")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
