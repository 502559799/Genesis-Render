"""In-memory, deterministic stage backgrounds for Studio's local renderer."""

from __future__ import annotations

import hashlib
import re

import numpy as np
from PIL import Image, ImageDraw, ImageOps


_WOOD = re.compile(
    r"木(?:质|制|板|纹|材|头|地板|桌|墙|台|饰面)|(?:实|原|橡|胡桃|松|榉|枫|柚)木"
    r"|\b(?:wood|wooden|woodgrain|hardwood|softwood|plywood|timber|parquet|mahogany)\b"
    r"|\b(?:oak|walnut|maple|pine|teak)\s+(?:boards?|planks?|panels?|flooring|floor|stage|"
    r"deck|backdrop|background|surface|texture|grain)\b", re.ASCII,
)
_TEAL = re.compile(r"青绿|青色|蓝绿|孔雀绿|绿松石|\b(?:teal|turquoise|aqua|cyan|blue[- ]green)\b", re.ASCII)
_NEGATION = re.compile(
    r"(?:无|非|不要|不含|没有|避免|不使用|不用|不带|禁止|\b(?:no|not|avoid|without|non-))"
    r"\s*(?:任何|any |a )?$", re.ASCII,
)


def _requested(pattern, text):
    for match in pattern.finditer(text):
        start = match.start()
        if not _NEGATION.search(text, max(0, start - 20), start) and not text.startswith("-free", match.end()):
            return True
    return False


def _plank(rng, w, h):
    """Cut one board. Bend both annual rings and fine fibres around the same knots."""
    def noise(cols, rows):
        samples = rng.standard_normal((rows, cols), dtype=np.float32)
        return np.asarray(Image.fromarray(samples).resize((w, h), Image.Resampling.BICUBIC))

    x = np.arange(w, dtype=np.float32)
    y = np.arange(h, dtype=np.float32)[:, None]
    flow = y + 3.3 * noise(max(2, w // 105), 3) + 0.55 * noise(w // 32, 6)
    tone = rng.uniform(-6, 6) + 4.5 * noise(max(2, w // 85), 5)

    # Only the short end pieces carry knots; the play area stays quiet.
    if w < 240:
        dx = (x - rng.uniform(0.32, 0.68) * w) / rng.uniform(10, 19)
        dy = y - rng.uniform(0.28, 0.72) * h
        radius = np.sqrt(dx**2 + (dy / rng.uniform(3, 6))**2)
        flow -= 1.45 * dy * np.exp(-0.32 * radius**2)
        tone -= 24 * np.exp(-2 * radius**2) + 11 * np.exp(-12 * (radius - 1)**2)

    phase = flow * rng.uniform(0.72, 1.12)
    tone += 3 * np.sin(phase) - 10 * (0.5 + 0.5 * np.cos(phase))**4
    fibres = np.arange(-32, h + 32, 0.8)
    tone += np.interp(flow, fibres, rng.normal(0, 4, len(fibres)))
    tone += 2.6 * noise(w // 14, h) + 1.6 * rng.standard_normal((h, w), dtype=np.float32)

    # Narrow bevels lit from above, with recessed shadow on the opposite lip.
    tone[:2] += [[17], [5]]
    tone[-3:] -= [[4], [14], [48]]
    tone[:, :2] += [12, 3]
    tone[:, -2:] -= [9, 38]
    return tone


def _inlays(image):
    """Antialias just one small turquoise and brass inlay, then mirror it."""
    tile = Image.new("RGBA", (96 * 3, 64 * 3))
    draw = ImageDraw.Draw(tile)

    def facet(color, *points):
        draw.polygon([(3 * x, 3 * y) for x, y in points], fill=color)

    facet("#1c1112", (12, 60), (12, 31), (31, 12), (92, 12), (34, 19), (19, 34))
    facet("#28655e", (14, 56), (14, 32), (32, 14), (86, 14), (34, 17), (17, 34))
    facet("#48a396", (14, 56), (14, 32), (32, 14), (86, 14), (33, 15), (15, 33))
    facet("#69b7a5", (15, 33), (33, 15), (34, 17), (17, 34))
    facet("#976035", (11, 16), (16, 11), (21, 16), (16, 21))
    facet("#dfae68", (11, 16), (16, 11), (21, 16), (16, 16))
    tile = tile.resize((96, 64), Image.Resampling.LANCZOS)
    for row, y in ((tile, 0), (ImageOps.flip(tile), image.height - tile.height)):
        image.paste(row, (0, y), row)
        mirror = ImageOps.mirror(row)
        image.paste(mirror, (image.width - tile.width, y), mirror)


def wood_backdrop(prompt: str, width: int, height: int) -> Image.Image | None:
    """Return an opaque RGBA stage, or None when no wood material was requested."""
    text = " ".join(prompt.casefold().split())
    if not _requested(_WOOD, text):
        return None
    if not (1 <= width <= 4096 and 1 <= height <= 4096):
        raise ValueError("Backdrop dimensions must be between 1 and 4096")

    seed = int.from_bytes(hashlib.sha256(text.encode("utf-8")).digest()[:8], "big")
    rng = np.random.default_rng(seed)
    # Fixed design resolution bounds all noise and lighting work, even for exports.
    grain = np.empty((360, 640), dtype=np.float32)
    edges = (0, 44, 96, 150, 210, 264, 316, 360)
    for i, (top, bottom) in enumerate(zip(edges, edges[1:])):
        joint = int(rng.integers(104, 213))
        if i % 2:
            joint = 640 - joint
        cuts = (0, 640) if i == 3 else (0, joint, 640)
        for left, right in zip(cuts, cuts[1:]):
            grain[top:bottom, left:right] = _plank(rng, right - left, bottom - top)

    x = np.linspace(-1, 1, 640, dtype=np.float32)
    y = np.linspace(-1, 1, 360, dtype=np.float32)[:, None]
    light = 0.16 + 0.84 * np.exp(-0.95 * (x**2 + (y + 0.06)**2)**1.4)
    pale = re.search(r"浅色|浅棕|浅木|淡色|\b(?:light|pale|blond)\s+(?:oak|pine|wood|maple)", text)
    tint = np.array((189, 141, 75) if pale else (127, 72, 33), dtype=np.float32)
    rgb = tint + grain[:, :, None] * np.array((1, 0.74, 0.48), dtype=np.float32)
    rgb *= light[:, :, None]
    rgb += (18, 10, 15)
    image = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8))
    if _requested(_TEAL, text):
        _inlays(image)
    if image.size != (width, height):
        image = image.resize((width, height), Image.Resampling.LANCZOS)
    return image.convert("RGBA")
