#!/usr/bin/env python3
"""
Genesis Render - Multimodal Asset Generation & Post-Processing Hub

Combines OhMyGame-style provider routing & sprite/video processing with
OpenGame-style 47-Tile Blob AutoTiling and zero-cost ABC/SFX audio synthesis.

Image provider="external" requires a configured local image CLI and never
falls back. The standalone "auto" mode also supports environment providers:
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
import random
import re
import shutil
import struct
import subprocess
import tempfile
import time
import urllib.request
import wave
from collections import deque
from functools import wraps
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageOps

if __package__:
    from . import studio_provider_run, studio_sheets
else:
    import studio_provider_run
    import studio_sheets

DEFAULT_PROVIDERS_CONFIG = Path.home() / ".config" / "genesis-render" / "providers.local.json"
PROVIDER_CREDIT_LIMITS = {"image": 30, "3d": 100}
_PROVIDER_ERRORS = {
    "not_configured": "Configure a local Asset Hub provider CLI first.",
    "timeout": "Asset generation timed out.",
    "cli_timeout": "The local asset CLI exceeded its process time limit.",
    "auth": "Provider authentication failed.",
    "quota": "Insufficient provider credits.",
    "budget": "Invalid or exceeded credit limit.",
    "invalid_png": "External image generation returned an invalid PNG.",
    "sheet_layout": "Cannot safely separate the requested sprite frames.",
    "provider": "Asset generation failed.",
}


class _ProviderError(Exception):
    """Only a fixed code crosses the provider boundary."""


def _provider_error_code(problem) -> str:
    if isinstance(problem, _ProviderError):
        return str(problem) if str(problem) in _PROVIDER_ERRORS else "provider"
    if isinstance(problem, (subprocess.TimeoutExpired, TimeoutError)):
        return "timeout"
    if isinstance(problem, dict):
        code = problem.get("error_code")
        if isinstance(code, str) and code in _PROVIDER_ERRORS:
            return code
        problem = " ".join(str(problem.get(k, "")) for k in
                           ("error_code", "error", "errors", "message", "rig_warning"))
    if isinstance(problem, subprocess.CalledProcessError):
        problem = problem.stderr or problem.stdout or ""
    # Inspect diagnostics locally, but never return the diagnostic or command.
    text = str(problem).lower()
    if re.search(r"time[ _-]?out|timed out|\b(408|504)\b", text):
        return "timeout"
    if re.search(r"not logged|log[ -]?in|unauthori[sz]ed|forbidden|\bauth\b|authenticat|"
                 r"(?:invalid|expired) token|token (?:is )?expired|\b(401|403)\b", text):
        return "auth"
    if re.search(r"insufficient (credits|balance)|not enough credits|\b(402|429)\b", text):
        return "quota"
    if re.search(r"max[ _-]credits|budget|credit limit", text):
        return "budget"
    if "quota" in text:
        return "quota"
    return "provider"


def _safe_generation(generate):
    """A failed job (including postprocessing) is never replayed or echoed."""
    @wraps(generate)
    def run(*args, **kwargs):
        try:
            return generate(*args, **kwargs)
        except Exception as exc:
            code = _provider_error_code(exc)
            return {"ok": False, "error_code": code, "error": _PROVIDER_ERRORS[code]}

    return run


def _provider_credit_limit(kind: str, cfg: dict, requested: int) -> int:
    ceiling = PROVIDER_CREDIT_LIMITS[kind]
    configured = cfg.get("max_credits", ceiling)
    if any(type(n) is not int or n <= 0 for n in (configured, requested)):
        raise _ProviderError("budget")
    return min(ceiling, configured, requested)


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
        if (isinstance(entry, dict) and isinstance(entry.get("cmd"), list) and entry["cmd"]
                and all(isinstance(tok, str) and tok for tok in entry["cmd"])):
            cmd = [str(Path(tok).expanduser()) if tok.startswith("~/") else tok for tok in entry["cmd"]]
            out = dict(entry)
            out["cmd"] = cmd
            return out
    except Exception:
        return None
    return None


def _run_external_provider(cmd: List[str], args: List[str], timeout: int = 480) -> Dict[str, Any]:
    try:
        proc = studio_provider_run.run_cli(cmd, args, timeout)
    except subprocess.TimeoutExpired:
        raise _ProviderError("cli_timeout") from None
    stdout = (proc.stdout or "").strip()
    if proc.returncode != 0:
        raise _ProviderError(_provider_error_code(proc.stderr or stdout))
    return json.loads(stdout) if stdout else {"ok": True}


def _require_external_result(result: dict) -> None:
    if (not isinstance(result, dict) or result.get("ok") is not True
            or result.get("provider") == "procedural" or result.get("fallback")):
        raise _ProviderError(_provider_error_code(result))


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
    if any(k in p for k in ("forest", "jungle", "grass", "slime", "leaf", "森林", "草地", "史莱姆", "绿")):
        return (78, 206, 98), (242, 208, 72), (24, 58, 38)
    if any(k in p for k in ("fox", "orange", "狐狸", "橙")):
        return (246, 124, 57), (255, 234, 177), (77, 41, 47)
    if any(k in p for k in ("ocean", "aqua", "blue", "海洋", "蓝")):
        return (44, 164, 215), (142, 247, 229), (27, 46, 89)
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


def _motif(prompt, keywords, defaults):
    text = prompt.casefold()
    for name, terms in keywords.items():
        if any(term in text for term in terms):
            return name
    return defaults[_seed_from_text(prompt) % len(defaults)]


def _landscape(prompt):
    """Compose on a common pixel grid, keeping the middle distance quiet for play."""
    theme = _motif(prompt, {
        "forest": ("forest", "pine", "jungle", "wood", "grove", "tree", "林", "树", "草地"),
        "sea": ("ocean", "sea", "coast", "beach", "lake", "water", "海", "湖", "水面"),
        "desert": ("desert", "dune", "canyon", "lava", "sand", "沙", "峡谷", "熔岩"),
        "city": ("city", "skyline", "urban", "cyber", "neon", "城市", "街", "霓虹", "赛博"),
        "space": ("space", "star", "galaxy", "planet", "cosmos", "星", "太空", "宇宙"),
    }, ("sea", "desert", "forest", "city", "space"))
    sky, horizon, far, near, ink, light = {
        "city": ("#131536", "#a0508d", "#543868", "#2d2955", "#101832", "#54dce8"),
        "forest": ("#205a71", "#afe4b4", "#64a996", "#327772", "#133f4c", "#fff4ae"),
        "sea": ("#2967a0", "#ffbd9d", "#608bb1", "#336f99", "#1f436b", "#ffedbd"),
        "desert": ("#693d76", "#ffb56c", "#bb5b59", "#803b57", "#452849", "#ffdf8d"),
        "space": ("#0e1235", "#403464", "#655593", "#372b62", "#1d1941", "#92e0fa"),
    }[theme]
    rng = random.Random(_seed_from_text(prompt))
    rand = rng.randint
    gradient = Image.linear_gradient("L").resize((320, 180))
    img = ImageOps.colorize(gradient, sky, horizon, whitepoint=170)
    draw = ImageDraw.Draw(img)
    sun = rng.choice((rand(52, 97), rand(222, 267)))
    if theme == "space":
        for _ in range(125):
            x, y = rand(0, 319), rand(0, 179)
            draw.point((x, y), rng.choice((far, light, "white")))
            if rand(0, 16) == 0:
                draw.line((x - 1, y, x + 1, y), light)
                draw.line((x, y - 2, x, y + 2), light)
        # A ring passes behind the planet, then in front of its shadow.
        orbit = (sun - 67, 50, sun + 67, 76)
        draw.ellipse(orbit, outline=light, width=2)
        draw.ellipse((sun - 38, 25, sun + 38, 101), light)
        draw.ellipse((sun - 34, 26, sun + 38, 101), far)
        draw.ellipse((sun - 22, 33, sun + 38, 101), near)
        draw.arc(orbit, 0, 180, light, width=2)
        for x in range(-15, 350, 30):
            y = rand(147, 184)
            draw.polygon([(x - 19, y + 11), (x, y), (x + 20, y + 9), (x + 4, y + 23)], ink)
            draw.line((x - 19, y + 11, x, y, x + 9, y + 4), far)
        return img

    draw.ellipse((sun - 20, 44, sun + 20, 84), light)
    for _ in range(14):
        x, y = rand(-20, 300), rand(30, 90)
        draw.line((x, y, x + rand(12, 58), y), horizon, width=rand(1, 2))
    if theme == "city":
        for layer, color in enumerate((far, near, ink)):
            x = -5
            while x < 320:
                w = rand(8, 24)
                y = rand(43 + 25 * layer, 106 + 13 * layer)
                draw.rectangle((x, y, x + w, 146), color)
                draw.rectangle((x + 2, y - 4, x + w - 4, y), color)
                if rand(0, 3) == 0:
                    draw.line((x + 3, y - 13, x + 3, y), color)
                    draw.point((x + 3, y - 13), light)
                if layer:
                    neon = rng.choice((light, "#fb80b2", "#f6c684"))
                    for j in range(y + 3, 144, 5):
                        if rand(0, 3) == 0:
                            draw.line((x + 2, j, x + w // 2, j), neon)
                    draw.line((x + w - 2, y + 3, x + w - 2, y + 11), neon)
                x += w + 1
        draw.rectangle((0, 147, 319, 179), near)
        for _ in range(90):
            x, y = rand(0, 319), rand(147, 179)
            draw.line((x, y, x + rand(2, 9), y), rng.choice((far, ink, light)))
    elif theme == "forest":
        for layer, color in enumerate((far, near, ink)):
            baseline = 124 + layer * 24
            draw.rectangle((0, baseline, 319, 180), color)
            for x in range(0, 330, 10 + 7 * layer):
                height = rand(30, 67) + abs(x - 160) * layer // 4
                tip = baseline - height
                draw.rectangle((x - 2, tip, x + 2, baseline), color)
                for tier in range(3):
                    span = height * (tier + 3) // 19
                    y = tip + tier * height // 5
                    draw.polygon([(x, y), (x - span, y + height // 2), (x + span, y + height // 2)], color)
        for _ in range(34):
            x, y = rand(0, 320), rand(75, 177)
            draw.rectangle((x, y, x + 1, y + 1), light)
    elif theme == "sea":
        for layer, color in enumerate((far, near, ink)):
            wave = [(x, 103 + 23 * layer + round((2 + layer) * math.sin(x / 13 + layer))) for x in range(321)]
            draw.polygon([(0, 180), *wave, (320, 180)], color)
            draw.line(wave, horizon if not layer else far)
        for _ in range(50):
            x, y = sun + rand(-18, 18), rand(105, 175)
            draw.line((x, y, x + rand(2, 13), y), light)
        boat = 319 - sun
        draw.polygon([(boat - 15, 117), (boat + 17, 117), (boat + 10, 123), (boat - 9, 123)], ink)
        draw.polygon([(boat, 87), (boat, 114), (boat - 12, 114)], light)
        draw.polygon([(boat + 3, 93), (boat + 15, 114), (boat + 3, 114)], near)
    else:
        for layer, color in enumerate((far, near, ink)):
            base = 113 + 26 * layer
            draw.rectangle((0, base, 319, 180), color)
            for _ in range(6):
                x, w = rand(-20, 285), rand(12, 38)
                y = base - rand(6, 45)
                draw.polygon([(x - 12, base), (x, y), (x + w, y), (x + w + 8, base)], color)
                draw.line((x - 4, y + 13, x, y, x + w, y), horizon)
    return img


def _sprite_frame(motif, palette, phase):
    """Draw each pose independently so animated silhouettes never cross cell edges."""
    primary, accent, dark = palette
    shade = tuple((p + d) // 2 for p, d in zip(primary, dark))
    ink, gleam = "#121527", "#fff4db"
    swing = round(3 * math.sin(phase))
    bob = round(2 * math.cos(phase))
    art = Image.new("RGBA", (32, 32))
    draw = ImageDraw.Draw(art)
    if motif == "burst":
        # A one-shot expanding effect, with a stationary pivot across all cells.
        t = phase / math.tau
        radius = 3 + round(10 * t)
        for i in range(8):
            a = i * math.pi / 4 + t * .35
            dx, dy = math.cos(a), math.sin(a)
            start = radius - round(3 * (1 - t))
            draw.line((16 + round(dx * start), 16 + round(dy * start),
                       16 + round(dx * radius), 16 + round(dy * radius)),
                      primary if i % 2 else accent, width=2 if t < .7 else 1)
        r = 1 + round(7 * t)
        draw.ellipse((16 - r, 16 - r, 16 + r, 16 + r), outline=gleam if t < .5 else primary)
        return art
    if motif == "ship":
        draw.polygon([(12, 21), (16 + swing, 27), (20, 21)], accent)
        draw.polygon([(14, 20), (16, 25), (18, 20)], gleam)
        draw.polygon([(3, 24), (6, 16), (16, 9), (26, 16), (29, 24), (16, 19)], shade)
        draw.line((4, 21, 16, 13, 28, 21), accent, width=2)
        draw.polygon([(11, 21), (14, 7), (16, 4), (18, 7), (21, 21)], primary)
        draw.polygon([(13, 17), (16, 9), (19, 17)], dark)
        draw.line((15, 14, 16, 11), gleam)
    elif motif == "fox":
        draw.polygon([(13, 24), (4, 21), (2, 11 + swing), (11, 16 + swing)], primary)
        draw.polygon([(2, 11 + swing), (8, 14 + swing), (4, 18 + swing)], accent)
        draw.ellipse((9, 14, 23, 25), shade)
        for x in (10 + swing, 19 - swing):
            draw.rectangle((x, 22, x + 4, 26), primary)
            draw.line((x, 26, x + 4, 26), accent)
        draw.polygon([(11, 16), (12, 5), (18, 10), (23, 6), (25, 14), (29, 16),
                      (23, 20), (17, 20)], primary)
        draw.polygon([(13, 16), (19, 17), (26, 15), (28, 17), (21, 21)], accent)
        draw.rectangle((21, 13, 22, 15), ink)
        draw.line((27, 16, 29, 16), ink, width=2)
    elif motif == "slime":
        draw.ellipse((6, 9 + swing, 26, 26), primary)
        draw.rounded_rectangle((4, 17, 28, 26), 4, primary)
        draw.line((7, 25, 24, 25), shade, width=2)
        draw.polygon([(15, 11 + swing), (10, 6 + swing), (14, 6 + swing),
                      (16, 9 + swing), (22, 6 + swing), (21, 9 + swing)], accent)
        draw.ellipse((9, 13 + swing, 12, 15 + swing), gleam)
        for x in (15, 22):
            draw.rectangle((x, 17 + swing // 2, x + 1, 20 + swing // 2), dark)
        draw.line((17, 21, 19, 22, 21, 21), ink)
    elif motif == "drone":
        for x in (3, 24):
            draw.rectangle((x, 12 - swing, x + 4, 21 - swing), shade)
            draw.line((x, 14 - swing, x + 4, 14 - swing), accent, width=2)
            draw.line((x + 2, 23 - swing, x + 2, 24 - swing), primary)
        draw.line((13, 10, 10, 5), dark, width=2)
        draw.ellipse((8, 4, 11, 7), accent)
        draw.rounded_rectangle((7, 9, 24, 23), 4, primary)
        draw.rounded_rectangle((9, 12, 23, 19), 3, ink)
        draw.ellipse((14 + swing, 13, 18 + swing, 17), accent)
        draw.point((15 + swing, 14), gleam)
        draw.line((13, 22, 19, 22), shade)
    elif motif == "moth":
        for side in (-1, 1):
            tip = 16 + 13 * side
            draw.polygon([(16, 16), (tip, 7 + swing), (tip - 2 * side, 17),
                          (16 + 9 * side, 24 - swing), (16, 20)], primary)
            draw.line((tip - side, 10 + swing, 16, 17, tip - 4 * side, 21 - swing), shade, width=2)
            x = 16 + 9 * side
            draw.ellipse((x - 1, 13 + swing, x + 1, 15 + swing), accent)
        draw.line((11, 6, 16, 13, 21, 6), dark)
        draw.ellipse((13, 10, 19, 23), dark)
        draw.rectangle((15, 12, 17, 14), gleam)
    elif motif == "coin":
        radius = 7 + round(3 * math.cos(phase))
        draw.ellipse((15 - radius, 6, 17 + radius, 27), shade)
        draw.ellipse((15 - radius, 5, 15 + radius, 25), primary, accent, width=2)
        draw.polygon([(15, 9), (15 + radius // 2, 15), (15, 21), (15 - radius // 2, 15)], shade)
        draw.line((13 + swing, 8, 15 + swing, 7), gleam, width=2)
    elif motif in ("gem", "card"):
        if motif == "card":
            draw.rounded_rectangle((6, 4, 26, 27), 3, dark, accent, width=2)
            draw.line((10, 24, 22, 24), shade)
        draw.polygon([(8, 13), (12, 8), (20, 8), (24, 13), (16, 23)], primary)
        draw.polygon([(8, 13), (19, 13), (16, 23)], shade)
        draw.polygon([(12, 8), (20, 8), (18 + swing, 13), (8, 13)], accent)
        draw.line((12, 10, 15, 9), gleam)
    else:
        # Wind-blown courier: asymmetric hood, short cape and two offset strides.
        for x in (11 + swing, 18 - swing):
            draw.rectangle((x, 21, x + 3, 26), dark)
            draw.line((x, 26, x + 5, 26), accent, width=2)
        draw.polygon([(14, 15), (8, 13), (3, 10 + swing), (5, 15 + swing),
                      (2, 18 + swing), (12, 18)], accent)
        draw.polygon([(9, 22), (14, 13), (21, 14), (24, 23), (17, 21)], shade)
        draw.line((11, 21, 17, 19, 23, 21), primary, width=2)
        draw.polygon([(8, 12), (12, 6), (18, 4), (24, 9), (25, 14), (17, 17), (10, 15)], primary)
        draw.polygon([(14, 11), (22, 8), (25, 14), (17, 16)], ink)
        draw.rectangle((20, 11, 21, 13), gleam)
        draw.line((11, 15, 18, 17, 23, 16), accent, width=2)
        draw.line((12, 8, 17, 6), gleam)

    border = Image.new("RGBA", art.size, ink)
    border.putalpha(art.getchannel("A").filter(ImageFilter.MaxFilter(3)))
    border.alpha_composite(art)
    cell = Image.new("RGBA", art.size)
    cell.paste(border, (0, bob))
    return cell


def _synthesize_procedural_image(
    prompt: str,
    width: int,
    height: int,
    kind: str = "sprite",
    frames: int = 1,
) -> Image.Image:
    primary, accent, dark = _palette_from_prompt(prompt)
    outline = (16, 18, 28, 255)

    if kind == "background":
        if __package__:
            from .studio_backdrops import wood_backdrop
        else:
            from studio_backdrops import wood_backdrop
        wood = wood_backdrop(prompt, width, height)
        if wood is not None:
            return wood
        return _landscape(prompt).resize((width, height), Image.Resampling.NEAREST).convert("RGBA")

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

    motif = _motif(prompt, {
        "burst": ("spark", "burst", "impact", "ripple", "涟漪", "火花", "光爆", "特效"),
        "ship": ("ship", "rocket", "shuttle", "plane", "飞船", "飞机", "火箭"),
        "fox": ("fox", "cat", "wolf", "dog", "狐", "猫", "狼", "狗"),
        "slime": ("slime", "blob", "sprout", "史莱姆", "果冻", "幼苗"),
        "drone": ("robot", "drone", "mecha", "机器人", "机甲", "无人机"),
        "moth": ("wing", "butterfly", "moth", "bat", "bird", "蝶", "蛾", "蝙蝠", "鸟"),
        "coin": ("coin", "token", "金币", "硬币"),
        "card": ("card", "icon", "potion", "shield", "卡牌", "图标", "药水"),
        "gem": ("gem", "orb", "star", "crystal", "宝石", "水晶", "星星"),
        "runner": ("hero", "runner", "knight", "mage", "ninja", "英雄", "骑士", "法师", "忍者"),
    }, ("fox", "runner", "moth", "drone", "slime"))
    n_frames = max(1, int(frames))
    fw = width // n_frames
    img = Image.new("RGBA", (fw * n_frames, height))
    for f in range(n_frames):
        cell = _sprite_frame(motif, (primary, accent, dark), math.tau * f / n_frames)
        img.paste(cell.resize((fw, height), Image.Resampling.NEAREST), (fw * f, 0))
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


def _external_png(cfg, prompt, width, height, kind, frames, capability, max_credits, remove_bg=True):
    """One CLI job per image (including a whole strip), never one job per frame."""
    limit = _provider_credit_limit("image", cfg, max_credits)
    if kind == "sprite":
        matte = ("Use true transparent alpha if available; otherwise a flat solid contrasting background, "
                 "no checkerboard" if frames > 1 and remove_bg
                 else "Transparent background or solid white")
        layout = (f"Exactly {frames} evenly spaced poses in one horizontal row, each centered in its own "
                  f"{width // frames}x{height} cell. Keep the same scale and baseline. Leave clear margins "
                  f"around every pose. {matte}, no cast shadows or grid.")
    elif kind == "background":
        layout = "Full bleed opaque landscape, layered depth, quiet center for gameplay, no characters or HUD."
    else:
        layout = "Seamless 3 by 3 terrain tile grid, no gutters."
    description = f"Original 2D game {kind}, {width}x{height} PNG. {layout} No text or logos. Subject: {prompt}"

    # Keep raw output and any provider sidecars out of the project. Responses
    # are untrusted; use only the agreed file, not a returned path or URL.
    with tempfile.TemporaryDirectory(prefix="genesis-image-") as tmp:
        path = Path(tmp) / "image.png"
        args = ["gen-image", "--prompt", description, "--out", str(path),
                "--max-credits", str(limit)]
        cap = capability or str(cfg.get("capability", "")).strip()
        if cap:
            args.extend(["--capability", cap])
        result = _run_external_provider(cfg["cmd"], args, timeout=studio_provider_run.IMAGE_SECONDS)
        _require_external_result(result)
        return normalize_external_png(path, width, height, kind, frames, remove_bg=remove_bg)


def normalize_external_png(path, width, height, kind, frames, *, remove_bg=True):
    """Apply the same checks and resizing to first downloads and recovered jobs."""
    if (path.is_symlink() or not path.is_file() or path.stat().st_nlink != 1
            or not 0 < path.stat().st_size <= 8 * 1024 * 1024):
        raise _ProviderError("invalid_png")
    try:
        with Image.open(path, formats=["PNG"]) as src:
            if src.n_frames != 1 or src.width * src.height > 4096 ** 2:
                raise _ProviderError("invalid_png")
            src.verify()
        with Image.open(path, formats=["PNG"]) as src:
            image = src.convert("RGBA")
    except _ProviderError:
        raise
    except Exception:
        raise _ProviderError("invalid_png") from None
    image.info.clear()  # Drop provider metadata, including embedded text and profiles.
    studio_provider_run.remember_image(path)
    size = (width, height)
    if frames > 1:
        aligned = image.width % frames == 0 and image.width * height == image.height * width
        if aligned and (image.width < width or image.height < height):
            raise _ProviderError("invalid_png")
        if kind == "sprite" and remove_bg:
            try:
                return studio_sheets.repack(image, size, frames, aligned=aligned)
            except ValueError:
                raise _ProviderError("sheet_layout") from None
        if not aligned:
            raise _ProviderError("sheet_layout")
    if image.width < width or image.height < height:
        raise _ProviderError("invalid_png")
    if image.size == size:
        return image
    if kind == "background":
        return ImageOps.fit(image, size, method=Image.Resampling.LANCZOS)
    if kind == "sprite" and frames == 1:
        matte = "white" if image.getextrema()[3][0] == 255 else (0, 0, 0, 0)
        return ImageOps.pad(image, size, method=Image.Resampling.LANCZOS, color=matte)
    return image.resize(size, Image.Resampling.LANCZOS)


@_safe_generation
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
    # Studio passes an explicit provider. Its offline and CLI-only paths must
    # not consult HTTP credentials, even when the caller has a configured API.
    api_url = os.environ.get("GENESIS_IMAGE_API_URL", "").strip() if provider == "auto" else ""
    api_key = os.environ.get("GENESIS_IMAGE_API_KEY", "").strip() if api_url else ""
    prefer_external = (
        provider == "external"
        or (provider == "auto" and os.environ.get("GENESIS_IMAGE_PROVIDER", "").strip().lower() == "external")
    )
    if prefer_external:
        cfg = _load_external_provider_cfg("image")
        if cfg is None:
            raise _ProviderError("not_configured")
        img = _external_png(cfg, prompt, width, height, kind, frames, capability, max_credits, remove_bg=remove_bg)
        img.save(out_path, format="PNG")
        used_provider = "external"
    elif api_url and api_key:
        api_model = os.environ.get("GENESIS_IMAGE_MODEL", "gpt-image-1").strip()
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
        try:
            out_path.write_bytes(base64.b64decode(body["data"][0]["b64_json"]))
            with Image.open(out_path, formats=["PNG"]) as src:
                src.verify()
        except Exception:
            raise _ProviderError("invalid_png") from None
        used_provider = f"remote:{api_model}"
    elif provider in ("auto", "procedural"):
        img = _synthesize_procedural_image(prompt, width, height, kind=kind, frames=frames)
        img.save(out_path)
    else:
        raise _ProviderError("provider")

    bg_info = finish_image(out_path, kind, remove_bg)
    with Image.open(out_path) as final_img:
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


def finish_image(out_path, kind, remove_bg):
    bg_info: Dict[str, Any] = {}
    if remove_bg and kind not in ("background", "tileset_3x3"):
        # Native alpha is authoritative. Flood-filling transparent black can
        # otherwise erase dark silhouettes and antialiasing inside a sprite.
        with Image.open(out_path) as image:
            alpha = image.convert("RGBA").getchannel("A").histogram()
        if alpha[255] == sum(alpha):
            bg_info = remove_background(out_path, out_path)
        else:
            bg_info = {"transparent_ratio": round(sum(alpha[:16]) / sum(alpha), 4)}

    return bg_info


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


@_safe_generation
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
    auto_rig: bool = False,
) -> Dict[str, Any]:
    if type(auto_rig) is not bool or provider not in ("auto", "external", "custom_url"):
        raise _ProviderError("provider")
    ext_cfg = _load_external_provider_cfg("3d") if provider in ("auto", "external") else None
    if ext_cfg is None and (provider == "external" or auto_rig):
        # HTTP cannot enforce the CLI-only route or perform the second rigging job.
        raise _ProviderError("not_configured")
    rel = str(out_glb.relative_to(project_dir)) if (project_dir and out_glb.is_relative_to(project_dir)) else str(out_glb)
    if ext_cfg is not None:
        limit = _provider_credit_limit("3d", ext_cfg, max_credits)
        out_glb.parent.mkdir(parents=True, exist_ok=True)
        # The adapter also writes a job record. Publish only the requested GLB.
        with tempfile.TemporaryDirectory(dir=out_glb.parent, prefix=".genesis-model-") as tmp:
            staged = Path(tmp) / "model.glb"
            cli_args = [
                "gen-3d",
                "--prompt",
                prompt,
                "--out",
                str(staged),
                "--face-limit",
                str(int(face_limit or ext_cfg.get("face_limit", 40000))),
                "--max-credits",
                str(limit),
            ]
            cap = capability or str(ext_cfg.get("capability", "")).strip()
            if cap:
                cli_args.extend(["--capability", cap])
            if image_path is not None:
                if not image_path.is_file():
                    raise _ProviderError("provider")
                cli_args.extend(["--image", str(image_path)])
            if project_id is not None:
                cli_args.extend(["--project", str(int(project_id))])
            if auto_rig:
                cli_args.append("--rig")
            timeout = studio_provider_run.RIGGED_SECONDS if auto_rig else studio_provider_run.MODEL_SECONDS
            ai_res = _run_external_provider(ext_cfg["cmd"], cli_args, timeout=timeout)
            _require_external_result(ai_res)
            # The adapter can report a successful model and a failed rig together.
            if auto_rig and (ai_res.get("rig_warning") or ai_res.get("rigged") is not True):
                raise _ProviderError(_provider_error_code(ai_res))
            studio_provider_run.finished()
            if staged.is_symlink() or not staged.is_file() or staged.stat().st_nlink != 1 or not staged.stat().st_size:
                raise _ProviderError("provider")
            staged.replace(out_glb)
        metadata = {"provider": "external", "rigged": ai_res.get("rigged") is True}
        for key in ("credits_quoted", "quota_after"):
            if type(ai_res.get(key)) is int and ai_res[key] >= 0:
                metadata[key] = ai_res[key]
    else:
        api_url = os.environ.get("GENESIS_3D_API_URL", "").strip()
        api_key = os.environ.get("GENESIS_3D_API_KEY", "").strip()
        if not api_url or not api_key:
            suggestions = search_builtin_assets(query="", media_type="model")["assets"]
            return {
                "ok": False,
                "error_code": "not_configured",
                "error": _PROVIDER_ERRORS["not_configured"],
                "available_builtin_models": [s["relative_path"] for s in suggestions[:10]],
            }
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
        metadata = {"provider": "remote_3d"}
    register_project_asset(project_dir, "model", rel, {"prompt": prompt, **metadata})
    return {
        "ok": True,
        "path": str(out_glb),
        "relative_path": rel,
        "recommended_scene_snippet": {"model": rel, "auto_normalize_size": 2.5, "ground_align": True},
        **metadata,
    }
