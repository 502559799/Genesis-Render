#!/usr/bin/env python3
"""
Genesis Render - Multimodal Asset Generation & Post-Processing Hub

Combines OhMyGame-style provider routing & sprite/video processing with
OpenGame-style 47-Tile Blob AutoTiling and zero-cost ABC/SFX audio synthesis.

External providers activate automatically when env vars are set:
  - Image: GENESIS_IMAGE_API_URL, GENESIS_IMAGE_API_KEY, GENESIS_IMAGE_MODEL
  - 3D GLB: GENESIS_3D_API_URL, GENESIS_3D_API_KEY, GENESIS_3D_PROVIDER (tripo|meshy)
  - Audio: GENESIS_AUDIO_API_URL, GENESIS_AUDIO_API_KEY
When keys are absent (or provider="procedural"), high-contrast pixel/shaded
procedural generators + numpy/WAV audio synthesis guarantee deterministic
offline playable outputs with zero external cost.
"""

import base64
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import tempfile
import time
import urllib.request
import wave
from collections import deque
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageDraw

DEFAULT_PROVIDERS_CONFIG = Path.home() / ".config" / "genesis-render" / "providers.local.json"


def _load_external_provider_cfg(kind: str) -> Optional[Dict[str, Any]]:
    """Load optional user-local external provider CLI config (never checked into Git)."""
    env_cmd = os.environ.get(
        "GENESIS_3D_PROVIDER_CMD" if kind == "3d" else "GENESIS_IMAGE_PROVIDER_CMD", ""
    ).strip()
    if env_cmd:
        return {"name": f"env:{kind}", "cmd": env_cmd.split()}

    cfg_override = os.environ.get("GENESIS_PROVIDERS_CONFIG", "").strip()
    cfg_path = Path(cfg_override).expanduser() if cfg_override else DEFAULT_PROVIDERS_CONFIG
    if not cfg_path.is_file():
        return None
    try:
        doc = json.loads(cfg_path.read_text(encoding="utf-8"))
        entry = doc.get(kind)
        if isinstance(entry, dict) and entry.get("cmd"):
            cmd = [str(Path(tok).expanduser()) if str(tok).startswith("~/") else str(tok) for tok in entry["cmd"]]
            out = dict(entry)
            out["cmd"] = cmd
            return out
    except Exception:
        return None
    return None


def _run_external_provider(cmd: List[str], args: List[str], timeout: int = 480) -> Dict[str, Any]:
    proc = subprocess.run(cmd + args, capture_output=True, text=True, timeout=timeout)
    stdout = (proc.stdout or "").strip()
    stderr = (proc.stderr or "").strip()
    if proc.returncode != 0:
        raise RuntimeError(stderr or stdout or f"provider exited with code {proc.returncode}")
    return json.loads(stdout) if stdout else {"ok": True}

REPO_ROOT = Path(__file__).resolve().parent.parent
BUILTIN_ASSETS_DIR = REPO_ROOT / "assets"


# ---------------------------------------------------------------------------
# Project Asset Registry (.genesis-studio/assets.json)
# ---------------------------------------------------------------------------
def register_project_asset(
    project_dir: Optional[Path],
    asset_type: str,
    rel_path: str,
    metadata: Dict[str, Any],
) -> None:
    if not project_dir:
        return
    reg_dir = project_dir / ".genesis-studio"
    reg_dir.mkdir(parents=True, exist_ok=True)
    reg_file = reg_dir / "assets.json"
    data: Dict[str, Any] = {"version": 1, "assets": []}
    if reg_file.is_file():
        try:
            loaded = json.loads(reg_file.read_text(encoding="utf-8"))
            if isinstance(loaded, dict) and isinstance(loaded.get("assets"), list):
                data = loaded
        except Exception:
            pass
    entry = {
        "path": rel_path,
        "type": asset_type,
        "updated_at": int(time.time()),
        **metadata,
    }
    data["assets"] = [a for a in data["assets"] if a.get("path") != rel_path]
    data["assets"].append(entry)
    reg_file.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def list_project_assets(project_dir: Path) -> Dict[str, Any]:
    reg_file = project_dir / ".genesis-studio" / "assets.json"
    if not reg_file.is_file():
        return {"ok": True, "version": 1, "assets": []}
    data = json.loads(reg_file.read_text(encoding="utf-8"))
    return {"ok": True, **data}


# ---------------------------------------------------------------------------
# 1. 2D Image Generation (OpenAI-compat API + Procedural Pixel/Sprite Synth)
# ---------------------------------------------------------------------------
def _seed_from_text(text: str) -> int:
    return int(hashlib.sha256(text.encode("utf-8")).hexdigest()[:8], 16)


def _palette_from_prompt(prompt: str) -> Tuple[Tuple[int, int, int], Tuple[int, int, int], Tuple[int, int, int]]:
    p = prompt.lower()
    if any(k in p for k in ("cyber", "neon", "sci-fi", "laser", "robot", "mecha", "赛博", "霓虹", "机甲")):
        return (36, 214, 255), (255, 64, 172), (18, 24, 48)
    if any(k in p for k in ("forest", "jungle", "grass", "slime", "leaf", "森林", "草地")):
        return (78, 206, 98), (242, 208, 72), (24, 58, 38)
    if any(k in p for k in ("fire", "lava", "dragon", "boss", "demon", "火焰", "熔岩")):
        return (248, 92, 46), (255, 212, 74), (58, 20, 22)
    if any(k in p for k in ("ice", "snow", "frost", "crystal", "冰雪", "水晶")):
        return (110, 220, 255), (230, 246, 255), (28, 48, 86)
    if any(k in p for k in ("gold", "coin", "treasure", "knight", "royal", "金币", "骑士")):
        return (255, 206, 56), (255, 244, 170), (62, 42, 24)
    seed = _seed_from_text(prompt)
    r1 = 90 + (seed & 0x7F)
    g1 = 90 + ((seed >> 8) & 0x7F)
    b1 = 90 + ((seed >> 16) & 0x7F)
    return (r1, g1, b1), (min(255, r1 + 65), min(255, g1 + 65), min(255, b1 + 65)), (24, 30, 46)


def _synthesize_procedural_image(
    prompt: str,
    width: int,
    height: int,
    kind: str = "sprite",
    frames: int = 1,
) -> Image.Image:
    primary, accent, dark = _palette_from_prompt(prompt)
    outline = (16, 18, 28, 255)
    seed = _seed_from_text(prompt)

    if kind == "background":
        arr = np.zeros((height, width, 4), dtype=np.uint8)
        ys = np.linspace(0.0, 1.0, height, dtype=np.float32)[:, None]
        top = np.array(dark, dtype=np.float32)
        mid = np.array(primary, dtype=np.float32) * 0.45 + top * 0.55
        bot = np.array(dark, dtype=np.float32) * 0.65
        rgb = np.where(ys < 0.65, top * (1.0 - ys / 0.65) + mid * (ys / 0.65), mid * (1.0 - (ys - 0.65) / 0.35) + bot * ((ys - 0.65) / 0.35))
        arr[:, :, :3] = np.clip(rgb, 0, 255).astype(np.uint8)[:, None, :]
        arr[:, :, 3] = 255
        img = Image.fromarray(arr, "RGBA")
        draw = ImageDraw.Draw(img)
        # Parallax silhouettes + stars
        rng = np.random.default_rng(seed)
        for _ in range(max(18, width // 18)):
            sx, sy = int(rng.integers(0, width)), int(rng.integers(0, int(height * 0.58)))
            br = int(rng.integers(150, 255))
            draw.rectangle([sx, sy, sx + 2, sy + 2], fill=(br, br, min(255, br + 20), 220))
        # Layered hills / skyline
        for layer, factor in ((0.62, 0.55), (0.76, 0.35)):
            col = tuple(int(c * factor) for c in dark) + (255,)
            pts = [(0, height)]
            steps = 16
            for i in range(steps + 1):
                x = int(i * width / steps)
                h_off = int(math.sin(i * 0.9 + seed * 0.01 + layer * 4.0) * height * 0.08)
                pts.append((x, int(height * layer) + h_off))
            pts.append((width, height))
            draw.polygon(pts, fill=col)
        return img

    if kind == "tileset_3x3":
        # Crisp 3x3 9-slice terrain sheet filling 100% of canvas with zero gaps
        cell = max(16, min(width, height) // 3)
        w3 = cell * 3
        img = Image.new("RGBA", (w3, w3), (0, 0, 0, 0))
        draw = ImageDraw.Draw(img)
        top_col = (min(255, primary[0] + 24), min(255, primary[1] + 30), min(255, primary[2] + 18), 255)
        body_col = (max(20, primary[0] // 2 + 24), max(20, primary[1] // 2 + 18), max(20, primary[2] // 2 + 16), 255)
        hi_col = (min(255, accent[0]), min(255, accent[1]), min(255, accent[2]), 255)
        shadow_col = (max(10, dark[0]), max(10, dark[1]), max(10, dark[2]), 255)
        border = max(3, cell // 8)
        for gy in range(3):
            for gx in range(3):
                x0, y0 = gx * cell, gy * cell
                x1, y1 = x0 + cell - 1, y0 + cell - 1
                draw.rectangle([x0, y0, x1, y1], fill=body_col)
                # Subtle brick / rock speckle texture inside tile
                step = max(6, cell // 4)
                for py in range(y0 + step // 2, y1 - 2, step):
                    for px in range(x0 + step // 2, x1 - 2, step):
                        if ((px + py + gx * 7 + gy * 13) % 3) == 0:
                            draw.rectangle([px, py, px + step // 2, py + step // 3], fill=shadow_col)
                if gy == 0:
                    draw.rectangle([x0, y0, x1, y0 + border + 2], fill=top_col)
                    draw.rectangle([x0, y0, x1, y0 + 2], fill=hi_col)
                if gy == 2:
                    draw.rectangle([x0, y1 - border, x1, y1], fill=shadow_col)
                if gx == 0:
                    draw.rectangle([x0, y0, x0 + border, y1], fill=outline)
                if gx == 2:
                    draw.rectangle([x1 - border, y0, x1, y1], fill=outline)
        return img

    # Character / item / card sprite (supports multi-frame horizontal sprite sheets!)
    n_frames = max(1, int(frames))
    fw = max(16, width // n_frames) if n_frames > 1 else width
    fh = height
    out_w = fw * n_frames
    # Render on crisp white background when remove_bg will clean it, or transparent directly
    img = Image.new("RGBA", (out_w, fh), (255, 255, 255, 255))
    draw = ImageDraw.Draw(img)
    p_low = prompt.lower()
    is_coin = any(k in p_low for k in ("coin", "gem", "orb", "star", "bullet", "proj", "金币", "宝石", "子弹"))
    is_card = any(k in p_low for k in ("card", "icon", "potion", "shield", "sword", "卡牌", "图标"))

    for f in range(n_frames):
        ox = f * fw
        bob = int(round(math.sin((f / max(1, n_frames)) * math.pi * 2.0) * (fh * 0.04)))
        leg_swing = int(round(math.sin((f / max(1, n_frames)) * math.pi * 2.0) * (fw * 0.12)))
        cx = ox + fw // 2
        cy = fh // 2 + bob

        if is_coin:
            rx = max(6, int(fw * (0.34 - 0.06 * abs(math.sin(f * 1.1)))))
            ry = max(6, int(fh * 0.34))
            draw.ellipse([cx - rx - 2, cy - ry - 2, cx + rx + 2, cy + ry + 2], fill=outline)
            draw.ellipse([cx - rx, cy - ry, cx + rx, cy + ry], fill=primary + (255,))
            draw.ellipse([cx - rx // 2, cy - ry // 2, cx + rx // 3, cy + ry // 3], fill=accent + (255,))
        elif is_card:
            pad_x, pad_y = max(4, fw // 10), max(4, fh // 10)
            draw.rounded_rectangle([ox + pad_x, pad_y, ox + fw - pad_x, fh - pad_y], radius=8, fill=dark + (255,), outline=accent + (255,), width=3)
            draw.polygon([(cx, pad_y + fh // 5), (cx + fw // 4, cy), (cx, fh - pad_y - fh // 5), (cx - fw // 4, cy)], fill=primary + (255,), outline=outline)
        else:
            # Articulated arcade character (head + visor + torso + swinging arms/legs + outline)
            bw = max(10, int(fw * 0.36))
            bh = max(12, int(fh * 0.32))
            hr = max(8, int(min(fw, fh) * 0.18))
            head_y = cy - bh // 2 - hr + 2
            # Legs
            leg_w = max(4, bw // 3)
            leg_h = max(8, int(fh * 0.22))
            ly0 = cy + bh // 2 - 2
            draw.rectangle([cx - bw // 2 + leg_swing - 1, ly0, cx - bw // 2 + leg_swing + leg_w + 1, ly0 + leg_h], fill=outline)
            draw.rectangle([cx - bw // 2 + leg_swing, ly0, cx - bw // 2 + leg_swing + leg_w, ly0 + leg_h - 1], fill=dark + (255,))
            draw.rectangle([cx + bw // 2 - leg_w - leg_swing - 1, ly0, cx + bw // 2 - leg_swing + 1, ly0 + leg_h], fill=outline)
            draw.rectangle([cx + bw // 2 - leg_w - leg_swing, ly0, cx + bw // 2 - leg_swing, ly0 + leg_h - 1], fill=dark + (255,))
            # Torso
            draw.rounded_rectangle([cx - bw // 2 - 2, cy - bh // 2 - 2, cx + bw // 2 + 2, cy + bh // 2 + 2], radius=4, fill=outline)
            draw.rounded_rectangle([cx - bw // 2, cy - bh // 2, cx + bw // 2, cy + bh // 2], radius=3, fill=primary + (255,))
            draw.rectangle([cx - bw // 4, cy - bh // 4, cx + bw // 4, cy + bh // 6], fill=accent + (255,))
            # Head + visor (facing right)
            draw.ellipse([cx - hr - 2, head_y - hr - 2, cx + hr + 2, head_y + hr + 2], fill=outline)
            draw.ellipse([cx - hr, head_y - hr, cx + hr, head_y + hr], fill=primary + (255,))
            draw.rectangle([cx, head_y - hr // 3, cx + hr - 1, head_y + hr // 4], fill=accent + (255,))
    return img


def remove_background(
    src_path: Path,
    out_path: Path,
    tolerance: int = 34,
    feather: int = 12,
) -> Dict[str, Any]:
    """Border flood-fill + chroma-distance feathering background removal (PIL + numpy)."""
    img = Image.open(src_path).convert("RGBA")
    arr = np.array(img, dtype=np.int16)
    h, w, _ = arr.shape
    if h < 2 or w < 2:
        img.save(out_path)
        return {"ok": True, "path": str(out_path), "width": w, "height": h, "transparent_ratio": 0.0}

    # Estimate background RGB from the 4 corners
    corners = np.array([arr[0, 0, :3], arr[0, w - 1, :3], arr[h - 1, 0, :3], arr[h - 1, w - 1, :3]])
    bg_rgb = np.median(corners, axis=0)

    diff = arr[:, :, :3] - bg_rgb[None, None, :]
    dist = np.sqrt(np.sum(diff * diff, axis=2))
    candidate = dist <= float(tolerance)

    # 4-connected flood fill seeded from all 4 image edges so interior highlights stay intact
    bg_mask = np.zeros((h, w), dtype=bool)
    q: deque[Tuple[int, int]] = deque()
    for x in range(w):
        for y in (0, h - 1):
            if candidate[y, x] and not bg_mask[y, x]:
                bg_mask[y, x] = True
                q.append((y, x))
    for y in range(h):
        for x in (0, w - 1):
            if candidate[y, x] and not bg_mask[y, x]:
                bg_mask[y, x] = True
                q.append((y, x))
    while q:
        cy, cx = q.popleft()
        for ny, nx in ((cy - 1, cx), (cy + 1, cx), (cy, cx - 1), (cy, cx + 1)):
            if 0 <= ny < h and 0 <= nx < w and not bg_mask[ny, nx] and candidate[ny, nx]:
                bg_mask[ny, nx] = True
                q.append((ny, nx))

    out = np.array(img, dtype=np.uint8)
    out[bg_mask, 3] = 0
    # Soft anti-aliased fringe immediately bordering removed background
    if feather > 0:
        dilated = np.zeros_like(bg_mask)
        dilated[1:, :] |= bg_mask[:-1, :]
        dilated[:-1, :] |= bg_mask[1:, :]
        dilated[:, 1:] |= bg_mask[:, :-1]
        dilated[:, :-1] |= bg_mask[:, 1:]
        fringe = dilated & (~bg_mask) & (dist <= float(tolerance + feather))
        if np.any(fringe):
            alpha_scale = np.clip((dist[fringe] - float(tolerance)) / float(max(1, feather)), 0.0, 1.0)
            out[fringe, 3] = (out[fringe, 3].astype(np.float32) * alpha_scale).astype(np.uint8)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(out, "RGBA").save(out_path)
    trans_ratio = float(np.mean(out[:, :, 3] < 16))
    return {
        "ok": True,
        "path": str(out_path),
        "width": w,
        "height": h,
        "transparent_ratio": round(trans_ratio, 4),
    }


def generate_image(
    prompt: str,
    out_path: Path,
    width: int = 256,
    height: int = 256,
    kind: str = "sprite",
    frames: int = 1,
    remove_bg: bool = True,
    provider: str = "auto",
    project_dir: Optional[Path] = None,
    capability: str = "",
    max_credits: int = 30,
) -> Dict[str, Any]:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    used_provider = "procedural"
    api_url = os.environ.get("GENESIS_IMAGE_API_URL", "").strip()
    api_key = os.environ.get("GENESIS_IMAGE_API_KEY", "").strip()
    api_model = os.environ.get("GENESIS_IMAGE_MODEL", "gpt-image-1").strip()
    prefer_external = (
        provider == "external"
        or (provider == "auto" and os.environ.get("GENESIS_IMAGE_PROVIDER", "").strip().lower() == "external")
    )
    ext_cfg = _load_external_provider_cfg("image") if prefer_external else None

    if ext_cfg is not None:
        try:
            cli_args = [
                "gen-image",
                "--prompt",
                prompt,
                "--out",
                str(out_path),
                "--max-credits",
                str(int(max_credits or ext_cfg.get("max_credits", 30))),
            ]
            cap = capability or str(ext_cfg.get("capability", "")).strip()
            if cap:
                cli_args.extend(["--capability", cap])
            ai_res = _run_external_provider(ext_cfg["cmd"], cli_args, timeout=240)
            if ai_res.get("ok") and out_path.is_file():
                used_provider = str(ai_res.get("provider", ext_cfg.get("name", "external")))
                if width > 0 and height > 0:
                    im = Image.open(out_path).convert("RGBA")
                    if im.size != (width, height):
                        im = im.resize((width, height), Image.Resampling.LANCZOS)
                        im.save(out_path)
        except Exception:
            img = _synthesize_procedural_image(prompt, width, height, kind=kind, frames=frames)
            img.save(out_path)
    elif provider != "procedural" and api_url and api_key:
        try:
            payload = json.dumps(
                {
                    "model": api_model,
                    "prompt": prompt,
                    "size": f"{width}x{height}",
                    "response_format": "b64_json",
                }
            ).encode("utf-8")
            req = urllib.request.Request(
                api_url,
                data=payload,
                headers={"Content-Type": "application/json", "Authorization": f"Bearer {api_key}"},
            )
            with urllib.request.urlopen(req, timeout=60) as resp:
                body = json.loads(resp.read().decode("utf-8"))
            b64 = body["data"][0]["b64_json"]
            out_path.write_bytes(base64.b64decode(b64))
            used_provider = f"remote:{api_model}"
        except Exception:
            img = _synthesize_procedural_image(prompt, width, height, kind=kind, frames=frames)
            img.save(out_path)
    else:
        img = _synthesize_procedural_image(prompt, width, height, kind=kind, frames=frames)
        img.save(out_path)

    bg_info: Dict[str, Any] = {}
    if remove_bg and kind not in ("background", "tileset_3x3"):
        bg_info = remove_background(out_path, out_path)

    final_img = Image.open(out_path)
    fw, fh = final_img.size
    rel = str(out_path.relative_to(project_dir)) if (project_dir and out_path.is_relative_to(project_dir)) else str(out_path)
    register_project_asset(
        project_dir,
        "image",
        rel,
        {"kind": kind, "prompt": prompt, "provider": used_provider, "width": fw, "height": fh, "frames": frames},
    )
    return {
        "ok": True,
        "path": str(out_path),
        "relative_path": rel,
        "provider": used_provider,
        "width": fw,
        "height": fh,
        "frames": frames,
        **({"transparent_ratio": bg_info["transparent_ratio"]} if "transparent_ratio" in bg_info else {}),
    }


# ---------------------------------------------------------------------------
# 2. Spritesheet Grid Split & Video Frame Strip -> Aligned Spritesheet
# ---------------------------------------------------------------------------
def split_sprite_grid(
    src_path: Path,
    out_dir: Path,
    cols: int,
    rows: int,
    remove_bg: bool = False,
) -> Dict[str, Any]:
    img = Image.open(src_path).convert("RGBA")
    w, h = img.size
    cw, ch = w // max(1, cols), h // max(1, rows)
    out_dir.mkdir(parents=True, exist_ok=True)
    frame_paths: List[str] = []
    idx = 0
    for r in range(rows):
        for c in range(cols):
            crop = img.crop((c * cw, r * ch, (c + 1) * cw, (r + 1) * ch))
            fp = out_dir / f"frame_{idx:03d}.png"
            crop.save(fp)
            if remove_bg:
                remove_background(fp, fp)
            frame_paths.append(str(fp))
            idx += 1
    meta = {
        "source": str(src_path),
        "cols": cols,
        "rows": rows,
        "frame_count": len(frame_paths),
        "frame_width": cw,
        "frame_height": ch,
        "frames": frame_paths,
    }
    (out_dir / "sprite_meta.json").write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    return {"ok": True, **meta}


def extract_video_to_spritesheet(
    video_path: Path,
    out_sheet: Path,
    frame_count: int = 6,
    frame_size: int = 128,
    do_remove_bg: bool = True,
) -> Dict[str, Any]:
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        return {"ok": False, "error": "ffmpeg not found on PATH"}
    tmp = Path(tempfile.mkdtemp(prefix="genesis_v2s_"))
    try:
        cmd = [
            ffmpeg,
            "-y",
            "-i",
            str(video_path),
            "-vf",
            f"fps={max(1, frame_count)}/2,scale={frame_size}:{frame_size}:force_original_aspect_ratio=decrease,"
            f"pad={frame_size}:{frame_size}:(ow-iw)/2:(oh-ih)/2:color=white",
            "-frames:v",
            str(frame_count),
            str(tmp / "f_%03d.png"),
        ]
        subprocess.run(cmd, capture_output=True, check=True)
        extracted = sorted(tmp.glob("f_*.png"))
        if not extracted:
            return {"ok": False, "error": "ffmpeg extracted 0 frames"}
        sheet = Image.new("RGBA", (frame_size * len(extracted), frame_size), (0, 0, 0, 0))
        for i, fp in enumerate(extracted):
            if do_remove_bg:
                remove_background(fp, fp)
            sheet.paste(Image.open(fp).convert("RGBA"), (i * frame_size, 0))
        out_sheet.parent.mkdir(parents=True, exist_ok=True)
        sheet.save(out_sheet)
        return {
            "ok": True,
            "path": str(out_sheet),
            "cols": len(extracted),
            "rows": 1,
            "frame_count": len(extracted),
            "frame_width": frame_size,
            "frame_height": frame_size,
        }
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


# ---------------------------------------------------------------------------
# 3. OpenGame-style 3x3 -> 7x7 (47-Tile Blob) TilesetProcessor + AutoTiler
# ---------------------------------------------------------------------------
def expand_tileset_3x3_to_7x7(src_3x3_path: Path, out_7x7_path: Path, tile_size: int = 64) -> Dict[str, Any]:
    """Expands a 3x3 9-slice tileset into a 7x7 47-tile Blobset (matching AutoTiler indices)."""
    raw = Image.open(src_3x3_path).convert("RGBA")
    sw, sh = raw.size
    cw, ch = sw // 3, sh // 3
    src_tiles: List[Image.Image] = []
    for gy in range(3):
        for gx in range(3):
            crop = raw.crop((gx * cw, gy * ch, (gx + 1) * cw, (gy + 1) * ch))
            src_tiles.append(crop.resize((tile_size, tile_size), Image.Resampling.NEAREST))

    TL, T, TR, L, C, R, BL, B, BR = range(9)
    half = tile_size // 2

    def compose_inner(corner_tile: Image.Image, quad: str) -> Image.Image:
        base = src_tiles[C].copy()
        if quad == "nw":
            patch = corner_tile.crop((0, 0, half, half))
            base.paste(patch, (0, 0))
        elif quad == "ne":
            patch = corner_tile.crop((half, 0, tile_size, half))
            base.paste(patch, (half, 0))
        elif quad == "sw":
            patch = corner_tile.crop((0, half, half, tile_size))
            base.paste(patch, (0, half))
        elif quad == "se":
            patch = corner_tile.crop((half, half, tile_size, tile_size))
            base.paste(patch, (half, half))
        return base

    sheet = Image.new("RGBA", (tile_size * 7, tile_size * 7), (0, 0, 0, 0))
    # Fill default center across all 49 cells, then specialize edges/corners/inner corners
    for idx in range(49):
        gx, gy = idx % 7, idx // 7
        tile = src_tiles[C]
        if idx == 0:
            tile = src_tiles[TL]
        elif idx == 6:
            tile = src_tiles[TR]
        elif idx == 42:
            tile = src_tiles[BL]
        elif idx == 48:
            tile = src_tiles[BR]
        elif 1 <= idx <= 5:
            tile = src_tiles[T]
        elif 43 <= idx <= 47:
            tile = src_tiles[B]
        elif gx == 0:
            tile = src_tiles[L]
        elif gx == 6:
            tile = src_tiles[R]
        elif idx == 33:
            tile = compose_inner(src_tiles[TL], "nw")
        elif idx == 34:
            tile = compose_inner(src_tiles[TR], "ne")
        elif idx == 40:
            tile = compose_inner(src_tiles[BL], "sw")
        elif idx == 41:
            tile = compose_inner(src_tiles[BR], "se")
        sheet.paste(tile, (gx * tile_size, gy * tile_size))

    out_7x7_path.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out_7x7_path)
    return {
        "ok": True,
        "path": str(out_7x7_path),
        "cols": 7,
        "rows": 7,
        "tile_size": tile_size,
        "width": tile_size * 7,
        "height": tile_size * 7,
    }


def _autotile_index(solid: List[List[bool]], x: int, y: int) -> int:
    h, w = len(solid), len(solid[0])
    if not solid[y][x]:
        return 0

    def is_s(cx: int, cy: int) -> bool:
        if cx < 0 or cx >= w or cy < 0 or cy >= h:
            return False
        return solid[cy][cx]

    n, s, e, w_ = is_s(x, y - 1), is_s(x, y + 1), is_s(x + 1, y), is_s(x - 1, y)
    nw, ne, sw, se = is_s(x - 1, y - 1), is_s(x + 1, y - 1), is_s(x - 1, y + 1), is_s(x + 1, y + 1)
    # 1-indexed tile IDs matching 7x7 Blobset layout
    if not n and not w_:
        return 1  # TL (0)
    if not n and not e:
        return 7  # TR (6)
    if not s and not w_:
        return 43  # BL (42)
    if not s and not e:
        return 49  # BR (48)
    if not n:
        return 4  # Top edge (3)
    if not s:
        return 46  # Bottom edge (45)
    if not w_:
        return 22  # Left edge (21)
    if not e:
        return 28  # Right edge (27)
    if not nw:
        return 34  # Inner NW (33)
    if not ne:
        return 35  # Inner NE (34)
    if not sw:
        return 41  # Inner SW (40)
    if not se:
        return 42  # Inner SE (41)
    return 18  # Center (17)


def generate_tilemap_from_ascii(
    ascii_rows: List[str],
    out_json: Path,
    tileset_texture: str,
    tile_size: int = 32,
    solid_chars: str = "#=",
    object_markers: Optional[Dict[str, str]] = None,
    project_dir: Optional[Path] = None,
) -> Dict[str, Any]:
    if not ascii_rows:
        return {"ok": False, "error": "ascii_rows must not be empty"}
    height = len(ascii_rows)
    width = max(len(r) for r in ascii_rows)
    norm_rows = [r.ljust(width, ".") for r in ascii_rows]
    solid_set = set(solid_chars)
    markers = object_markers or {"P": "player_spawn", "C": "coin", "E": "enemy_spawn", "G": "goal"}

    solid_grid = [[norm_rows[y][x] in solid_set for x in range(width)] for y in range(height)]
    data: List[int] = []
    objects: List[Dict[str, Any]] = []
    for y in range(height):
        for x in range(width):
            ch = norm_rows[y][x]
            data.append(_autotile_index(solid_grid, x, y))
            if ch in markers:
                objects.append(
                    {
                        "type": markers[ch],
                        "marker": ch,
                        "tile_x": x,
                        "tile_y": y,
                        "x": x * tile_size + tile_size * 0.5,
                        "y": y * tile_size + tile_size * 0.5,
                    }
                )

    tilemap = {
        "schema_version": 1,
        "width": width,
        "height": height,
        "tile_size": tile_size,
        "tileset": {"texture": tileset_texture, "cols": 7, "rows": 7},
        "tiles": data,
        "objects": objects,
    }
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(tilemap, indent=2) + "\n", encoding="utf-8")
    rel = str(out_json.relative_to(project_dir)) if (project_dir and out_json.is_relative_to(project_dir)) else str(out_json)
    register_project_asset(
        project_dir,
        "tilemap",
        rel,
        {"width": width, "height": height, "tile_size": tile_size, "objects": len(objects)},
    )
    return {
        "ok": True,
        "path": str(out_json),
        "relative_path": rel,
        "width": width,
        "height": height,
        "tile_size": tile_size,
        "solid_tiles": sum(1 for t in data if t > 0),
        "object_count": len(objects),
    }


# ---------------------------------------------------------------------------
# 4. Zero-Cost Audio Synthesis (ABC Notation BGM + 12 Retro/Modern Game SFX)
# ---------------------------------------------------------------------------
SAMPLE_RATE = 44100
NOTE_SEMITONES = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


def _write_stereo_wav(path: Path, mono: np.ndarray) -> float:
    mono = np.clip(mono, -0.95, 0.95)
    pcm = (mono * 32767.0).astype(np.int16)
    stereo = np.column_stack([pcm, pcm]).reshape(-1)
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(SAMPLE_RATE)
        wf.writeframes(stereo.tobytes())
    return len(mono) / float(SAMPLE_RATE)


def _synth_sfx_wave(preset: str, pitch_scale: float = 1.0) -> np.ndarray:
    p = preset.lower()
    rng = np.random.default_rng(_seed_from_text(p))

    def env(n: int, attack: float = 0.008, decay: float = 0.25) -> np.ndarray:
        t = np.linspace(0.0, 1.0, n, dtype=np.float32)
        a = np.clip(t / max(1e-4, attack), 0.0, 1.0)
        d = np.exp(-t / max(1e-4, decay))
        return a * d

    if p == "jump":
        dur = 0.22
        t = np.linspace(0.0, dur, int(SAMPLE_RATE * dur), dtype=np.float32)
        freq = (240.0 + 520.0 * (t / dur)) * pitch_scale
        phase = 2.0 * math.pi * np.cumsum(freq) / SAMPLE_RATE
        return 0.45 * np.sign(np.sin(phase)) * env(len(t), 0.03, 0.45)
    if p == "coin":
        n1, n2 = int(SAMPLE_RATE * 0.07), int(SAMPLE_RATE * 0.20)
        t1 = np.arange(n1, dtype=np.float32) / SAMPLE_RATE
        t2 = np.arange(n2, dtype=np.float32) / SAMPLE_RATE
        w1 = 0.45 * np.sin(2 * math.pi * 987.77 * pitch_scale * t1) * env(n1, 0.02, 0.6)
        w2 = 0.45 * np.sin(2 * math.pi * 1318.51 * pitch_scale * t2) * env(n2, 0.02, 0.4)
        return np.concatenate([w1, w2])
    if p in ("laser", "shoot"):
        dur = 0.18
        t = np.linspace(0.0, dur, int(SAMPLE_RATE * dur), dtype=np.float32)
        freq = (1100.0 * np.exp(-6.5 * t) + 140.0) * pitch_scale
        phase = 2.0 * math.pi * np.cumsum(freq) / SAMPLE_RATE
        return 0.42 * (2.0 * ((phase / (2 * math.pi)) % 1.0) - 1.0) * env(len(t), 0.02, 0.42)
    if p in ("hit", "damage"):
        dur = 0.16
        n = int(SAMPLE_RATE * dur)
        t = np.arange(n, dtype=np.float32) / SAMPLE_RATE
        noise = rng.uniform(-1.0, 1.0, n).astype(np.float32)
        thump = np.sin(2 * math.pi * (150.0 * np.exp(-10.0 * t)) * pitch_scale * t)
        return 0.55 * (0.55 * noise + 0.45 * thump) * env(n, 0.01, 0.28)
    if p == "explosion":
        dur = 0.48
        n = int(SAMPLE_RATE * dur)
        noise = rng.uniform(-1.0, 1.0, n).astype(np.float32)
        # Low-pass moving average for deep boom
        kernel = np.ones(16, dtype=np.float32) / 16.0
        boom = np.convolve(noise, kernel, mode="same")
        return 0.72 * boom * env(n, 0.02, 0.35)
    if p in ("powerup", "victory", "heal"):
        notes = [523.25, 659.25, 783.99, 1046.5] if p != "heal" else [440.0, 554.37, 659.25]
        chunks = []
        for f in notes:
            n = int(SAMPLE_RATE * 0.09)
            t = np.arange(n, dtype=np.float32) / SAMPLE_RATE
            wave_part = 0.42 * (0.7 * np.sin(2 * math.pi * f * pitch_scale * t) + 0.3 * np.sin(4 * math.pi * f * pitch_scale * t))
            chunks.append(wave_part * env(n, 0.04, 0.55))
        return np.concatenate(chunks)
    if p in ("gameover", "defeat"):
        notes = [392.0, 349.23, 311.13, 261.63]
        chunks = []
        for f in notes:
            n = int(SAMPLE_RATE * 0.14)
            t = np.arange(n, dtype=np.float32) / SAMPLE_RATE
            chunks.append(0.42 * np.sign(np.sin(2 * math.pi * f * pitch_scale * t)) * env(n, 0.03, 0.55))
        return np.concatenate(chunks)
    # Default crisp UI click / card / shield blip
    dur = 0.09
    t = np.arange(int(SAMPLE_RATE * dur), dtype=np.float32) / SAMPLE_RATE
    base_f = 680.0 if p == "click" else (520.0 if p == "card" else 420.0)
    return 0.38 * np.sin(2 * math.pi * base_f * pitch_scale * t) * env(len(t), 0.02, 0.35)


def _synth_abc_bgm(abc_notation: str, default_bpm: float = 128.0) -> np.ndarray:
    bpm = default_bpm
    unit_len = 0.125  # L:1/8
    body_lines: List[str] = []
    for line in abc_notation.splitlines():
        st = line.strip()
        if not st or st.startswith("%"):
            continue
        if re.match(r"^[A-Za-z]:", st):
            if st.startswith("Q:"):
                m = re.search(r"=\s*(\d+)", st)
                if m:
                    bpm = float(m.group(1))
            elif st.startswith("L:"):
                m = re.search(r"(\d+)\s*/\s*(\d+)", st)
                if m:
                    unit_len = float(m.group(1)) / max(1.0, float(m.group(2)))
        else:
            body_lines.append(st)
    body = " ".join(body_lines)
    if "|:" in body and ":|" in body:
        body = body.replace("|:", "").replace(":|", "") + " " + body.replace("|:", "").replace(":|", "")

    beat_sec = 60.0 / max(40.0, min(260.0, bpm))
    unit_sec = beat_sec * (unit_len / 0.25)

    tokens = re.findall(r"([_^=]?)([A-Ga-gz])([,']*)(\d*(?:/\d*)?)", body)
    if not tokens:
        tokens = [("", n, "", "") for n in "CEGcBAGFEGCed2c2"]

    lead_chunks: List[np.ndarray] = []
    bass_chunks: List[np.ndarray] = []
    for acc, letter, oct_mod, dur_mod in tokens:
        mult = 1.0
        if dur_mod:
            if "/" in dur_mod:
                parts = dur_mod.split("/", 1)
                num = float(parts[0]) if parts[0] else 1.0
                den = float(parts[1]) if parts[1] else 2.0
                mult = num / max(1.0, den)
            else:
                mult = float(dur_mod)
        dur = max(0.04, unit_sec * mult)
        n = int(SAMPLE_RATE * dur)
        t = np.arange(n, dtype=np.float32) / SAMPLE_RATE
        if letter == "z":
            lead_chunks.append(np.zeros(n, dtype=np.float32))
            bass_chunks.append(np.zeros(n, dtype=np.float32))
            continue
        semi = NOTE_SEMITONES[letter.upper()]
        octave = 4 if letter.isupper() else 5
        octave += oct_mod.count("'") - oct_mod.count(",")
        if acc == "^":
            semi += 1
        elif acc == "_":
            semi -= 1
        midi = (octave + 1) * 12 + semi
        freq = 440.0 * (2.0 ** ((midi - 69) / 12.0))
        bass_freq = freq * 0.5
        env = np.minimum(1.0, t / 0.01) * np.exp(-t / max(0.08, dur * 0.75))
        # Warm square/pulse lead + triangle sub-bass
        lead = 0.26 * (0.65 * np.sign(np.sin(2 * math.pi * freq * t)) + 0.35 * np.sin(2 * math.pi * freq * t)) * env
        bass = 0.18 * (2.0 / math.pi) * np.arcsin(np.sin(2 * math.pi * bass_freq * t)) * env
        lead_chunks.append(lead)
        bass_chunks.append(bass)

    return np.concatenate(lead_chunks) + np.concatenate(bass_chunks)


def generate_audio(
    out_wav: Path,
    audio_type: str = "sfx",
    preset: str = "coin",
    abc_notation: str = "",
    tempo: float = 128.0,
    pitch_scale: float = 1.0,
    project_dir: Optional[Path] = None,
) -> Dict[str, Any]:
    if audio_type == "bgm":
        abc = abc_notation.strip() or (
            "X:1\nT:Genesis Theme\nM:4/4\nL:1/8\nQ:1/4="
            f"{int(tempo)}\nK:C\n|: CEGc BAGF | EGCe d2c2 | FAcf edcB | G2B2 c4 :|"
        )
        samples = _synth_abc_bgm(abc, default_bpm=tempo)
        used_src = "abc_synth"
    else:
        samples = _synth_sfx_wave(preset, pitch_scale=pitch_scale)
        used_src = f"sfx_synth:{preset}"

    dur = _write_stereo_wav(out_wav, samples)
    rel = str(out_wav.relative_to(project_dir)) if (project_dir and out_wav.is_relative_to(project_dir)) else str(out_wav)
    register_project_asset(
        project_dir,
        "audio",
        rel,
        {"audio_type": audio_type, "source": used_src, "duration_sec": round(dur, 3)},
    )
    return {
        "ok": True,
        "path": str(out_wav),
        "relative_path": rel,
        "source": used_src,
        "duration_sec": round(dur, 3),
        "sample_rate": SAMPLE_RATE,
    }


# ---------------------------------------------------------------------------
# 5. Built-in Asset Discovery + 3D GLB Provider Adapter
# ---------------------------------------------------------------------------
def search_builtin_assets(
    query: str = "",
    media_type: str = "all",
    copy_to_project: Optional[Path] = None,
) -> Dict[str, Any]:
    ext_map = {
        "model": {".glb", ".gltf", ".fbx"},
        "texture": {".png", ".jpg", ".jpeg", ".hdr"},
        "audio": {".wav", ".mp3"},
    }
    q = query.lower().strip()
    results: List[Dict[str, Any]] = []
    if BUILTIN_ASSETS_DIR.is_dir():
        for p in sorted(BUILTIN_ASSETS_DIR.rglob("*")):
            if not p.is_file():
                continue
            ext = p.suffix.lower()
            mtype = next((k for k, exts in ext_map.items() if ext in exts), None)
            if not mtype:
                continue
            if media_type != "all" and mtype != media_type:
                continue
            rel = p.relative_to(BUILTIN_ASSETS_DIR).as_posix()
            if q and q not in rel.lower():
                continue
            item: Dict[str, Any] = {
                "type": mtype,
                "relative_path": rel,
                "source_path": str(p),
                "size_bytes": p.stat().st_size,
            }
            if copy_to_project:
                dst = copy_to_project / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(p, dst)
                if ext == ".gltf":
                    bin_src = p.with_suffix(".bin")
                    if bin_src.is_file():
                        shutil.copy2(bin_src, dst.with_suffix(".bin"))
                item["copied_to"] = str(dst)
                register_project_asset(copy_to_project, mtype, rel, {"origin": "builtin_library"})
            results.append(item)
    return {"ok": True, "count": len(results), "assets": results[:50]}


def generate_3d_asset(
    prompt: str,
    out_glb: Path,
    project_dir: Optional[Path] = None,
    image_path: Optional[Path] = None,
    face_limit: int = 40000,
    max_credits: int = 100,
    capability: str = "",
    project_id: Optional[int] = None,
    provider: str = "auto",
) -> Dict[str, Any]:
    # 1. Preferred path: user-configured local external 3D provider CLI (~/.config/genesis-render/providers.local.json)
    ext_cfg = _load_external_provider_cfg("3d") if provider in ("auto", "external") else None
    if ext_cfg is not None:
        try:
            cli_args = [
                "gen-3d",
                "--prompt",
                prompt,
                "--out",
                str(out_glb),
                "--face-limit",
                str(int(face_limit or ext_cfg.get("face_limit", 40000))),
                "--max-credits",
                str(int(max_credits or ext_cfg.get("max_credits", 100))),
            ]
            cap = capability or str(ext_cfg.get("capability", "")).strip()
            if cap:
                cli_args.extend(["--capability", cap])
            if image_path is not None and image_path.is_file():
                cli_args.extend(["--image", str(image_path)])
            if project_id is not None:
                cli_args.extend(["--project", str(int(project_id))])
            ai_res = _run_external_provider(ext_cfg["cmd"], cli_args, timeout=600)
            rel = str(out_glb.relative_to(project_dir)) if (project_dir and out_glb.is_relative_to(project_dir)) else str(out_glb)
            register_project_asset(
                project_dir,
                "model",
                rel,
                {
                    "prompt": prompt,
                    "provider": ai_res.get("provider", ext_cfg.get("name", "external_3d")),
                    "task_id": ai_res.get("task_id"),
                    "asset_id": ai_res.get("asset_id"),
                    "credits_quoted": ai_res.get("credits_quoted"),
                    "validation": ai_res.get("validation"),
                },
            )
            return {
                **ai_res,
                "relative_path": rel,
                "recommended_scene_snippet": {"model": rel, "auto_normalize_size": 2.5, "ground_align": True},
            }
        except Exception as exc:
            return {"ok": False, "error": f"External 3D provider failed: {exc}"}

    # 2. Optional custom HTTP 3D endpoint via env
    api_url = os.environ.get("GENESIS_3D_API_URL", "").strip()
    api_key = os.environ.get("GENESIS_3D_API_KEY", "").strip()
    if not api_url or not api_key:
        # Graceful fallback: recommend matching built-in GLB or procedural mesh
        suggestions = search_builtin_assets(query="", media_type="model")["assets"]
        return {
            "ok": False,
            "error": (
                "No external 3D provider configured (~/.config/genesis-render/providers.local.json or "
                "GENESIS_3D_API_URL / GENESIS_3D_API_KEY). Configure a local provider CLI or use "
                "genesis_search_assets(media_type='model', copy_to_project=...) to reuse built-in GLBs."
            ),
            "available_builtin_models": [s["relative_path"] for s in suggestions[:10]],
        }
    try:
        payload = json.dumps({"prompt": prompt, "format": "glb"}).encode("utf-8")
        req = urllib.request.Request(
            api_url,
            data=payload,
            headers={"Content-Type": "application/json", "Authorization": f"Bearer {api_key}"},
        )
        with urllib.request.urlopen(req, timeout=180) as resp:
            raw = resp.read()
        out_glb.parent.mkdir(parents=True, exist_ok=True)
        out_glb.write_bytes(raw)
        rel = str(out_glb.relative_to(project_dir)) if (project_dir and out_glb.is_relative_to(project_dir)) else str(out_glb)
        register_project_asset(project_dir, "model", rel, {"prompt": prompt, "provider": "remote_3d"})
        return {
            "ok": True,
            "path": str(out_glb),
            "relative_path": rel,
            "recommended_scene_snippet": {"model": rel, "auto_normalize_size": 2.5, "ground_align": True},
        }
    except Exception as exc:
        return {"ok": False, "error": f"3D generation request failed: {exc}"}
