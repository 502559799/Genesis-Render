"""Offline checks for screen-space art. A queued quad is not proof of visible pixels."""

import json
import math
from pathlib import Path

from PIL import Image, ImageChops

if __package__:
    from .genesis_cli import scene_media
else:
    from genesis_cli import scene_media


def screen_textures(project, required=None):
    """Index scene PNGs and Studio's Lua-only images locally, never open IPC paths."""
    manifest = json.loads((project / "genesis.project.json").read_text(encoding="utf-8"))
    root = project / manifest.get("asset_root", ".")
    scene = root / manifest["entry_scene"]
    if not scene.is_file():
        return {}
    textures = {}
    base = project.resolve()

    def index(path):
        if not path.resolve().is_relative_to(base) or not path.is_file():
            return
        # Player strips absolute paths. Never guess when basenames collide.
        if textures.setdefault(path.name, path) != path:
            textures[path.name] = None

    for group in (required or {}).values():
        for rel in group:
            index(root / rel)
    for path in (root / "textures").glob("*.png"):
        index(path)
    for node in json.loads(scene.read_text(encoding="utf-8")).get("entities", []):
        if not isinstance(node, dict) or not isinstance(node.get("components"), dict):
            continue
        for name, sprite in scene_media(node["components"]):
            if name in ("video", "video_player") or not sprite.get("screen_space", True):
                continue
            rel = sprite.get("texture", sprite.get("atlas"))
            if not isinstance(rel, str) or not rel.lower().endswith(".png"):
                continue
            index(root / rel)
    return textures


def _match(frame, sprite, path, logical):
    """Probe opaque pixels of the submitted UV region, including flips and frame selection.

    Return None for ambiguous cases. Clip before sampling so a very large or
    partially offscreen quad never allocates a sprite-sized bitmap.
    """
    tint, uv = sprite.get("tint"), sprite.get("uv")
    if (not tint or not uv or len(tint) != 4 or len(uv) != 4 or path.stat().st_size > 8 * 1024 * 1024
            or not all(type(v) in (float, int) and math.isfinite(v) for v in (*uv, *tint))
            or tint[3] < .9 or not all(0 <= v <= 1 for v in uv)):
        return None
    x, y, w, h = sprite["rect"]
    sx, sy = frame.width / logical[0], frame.height / logical[1]
    cx, cy = x + w / 2, y + h / 2
    angle = math.radians(sprite.get("rotation", 0))
    c, s = math.cos(angle), math.sin(angle)
    rx, ry = (abs(w*c) + abs(h*s)) / 2, (abs(w*s) + abs(h*c)) / 2
    left, top = max(0, math.floor((cx-rx)*sx)), max(0, math.floor((cy-ry)*sy))
    right, bottom = min(frame.width, math.ceil((cx+rx)*sx)), min(frame.height, math.ceil((cy+ry)*sy))
    if "clip" in sprite:
        x0, y0, cw, ch = sprite["clip"]
        left, top = max(left, math.floor(x0*sx)), max(top, math.floor(y0*sy))
        right, bottom = min(right, math.ceil((x0+cw)*sx)), min(bottom, math.ceil((y0+ch)*sy))
    if (right - left < 4 or bottom - top < 4
            or (right-left)*(bottom-top) < .10 * min(frame.width*frame.height, w*h*sx*sy)):
        return None
    with Image.open(path, formats=["PNG"]) as source:
        if source.width * source.height > 4 * 1024 * 1024:
            return None
        u, v, u1, v1 = uv
        # Crop first so a rotated atlas cell cannot sample an adjacent pose.
        cell = source.crop((min(u, u1)*source.width, min(v, v1)*source.height,
                            max(u, u1)*source.width, max(v, v1)*source.height)).convert("RGBA")
        if not cell.width or not cell.height:
            return None
        du = math.copysign(cell.width / w, u1-u)
        dv = math.copysign(cell.height / h, v1-v)
        dx, dy = left / sx - cx, top / sy - cy
        # Invert the screen rotation about the quad's centre, then map to the selected UVs.
        transform = (du*c/sx, du*s/sy, cell.width/2 + du*(dx*c + dy*s),
                     -dv*s/sx, dv*c/sy, cell.height/2 + dv*(-dx*s + dy*c))
        expected = cell.transform(
            (right - left, bottom - top), Image.Transform.AFFINE, transform, Image.Resampling.BILINEAR)
    opaque = expected.getchannel("A").point(lambda a: 255 if a >= 240 else 0)
    count = opaque.histogram()[255]
    if count < 16:
        return None
    # Allow texture filtering, quantization and partial occlusion by effects/UI.
    actual = frame.crop((left, top, right, bottom))
    rgb = expected.convert("RGB")
    if tint[:3] != [1, 1, 1]:
        rgb = rgb.point([min(255, max(0, round(i*k))) for k in tint[:3] for i in range(256)])
    r, g, b = ImageChops.difference(rgb, actual).split()
    errors = ImageChops.lighter(ImageChops.lighter(r, g), b)
    matches = sum(errors.histogram(opaque)[:33])
    if matches < 16:
        return 0.0
    fraction = matches / count
    # A uniform cover can still match all the black outlines of a detailed
    # sprite. Do not count that coincidence as evidence of the subject.
    if fraction < .5 and all(low == high for low, high in actual.getextrema()):
        return 0.0
    return fraction


def _ui_images(sample, textures, logical):
    for widget in sample.get("ui_widgets", []):
        # Immediate images use label. A scene image's label is arbitrary display text.
        asset = widget.get("asset") if "entity_id" in widget else widget.get("label")
        if widget.get("kind") != "image" or not isinstance(asset, str):
            continue
        name = Path(asset).name
        if not textures.get(name):
            continue
        clip = [widget.get(k) for k in ("x", "y", "w", "h")]
        rect = widget.get("image_rect", clip)
        if len(rect) != 4 or not all(type(v) in (float, int) and math.isfinite(v) for v in (*rect, *clip)):
            continue
        x, y, w, h = rect
        if w > 0 and h > 0 and x < logical[0] and y < logical[1] and x + w > 0 and y + h > 0:
            yield dict(asset=name, rect=rect, clip=clip, preserve_aspect=widget.get("preserve_aspect"),
                       rotation=0, uv=widget.get("uv"), tint=widget.get("tint"),
                       sheet_fallback=widget.get("sheet_fallback"))


def _check_cell(item, frames):
    # A pixel match against the wrong crop (even the whole strip) is still a bad binding.
    uv = item.get("uv")
    if isinstance(uv, list) and len(uv) == 4 and all(type(v) in (int, float) and 0 <= v <= 1 for v in uv):
        left, right = sorted((uv[0] * frames, uv[2] * frames))
        # ECS insets each 64px cell by half a texel. GameUI uses exact edges.
        tolerance = 0.5 / 64 + 1e-5
        top, bottom = sorted((uv[1], uv[3]))
        if (not item.get("sheet_fallback") and abs(left - round(left)) <= tolerance and
                abs(right - round(left) - 1) <= tolerance and top <= tolerance and 1 - bottom <= tolerance):
            return
    raise ValueError(f'{item["asset"]}: show one aligned cell of the {frames}-frame sheet. '
                     f'Use sprite columns={frames}, rows=1 and frame_count={frames}, or game_ui:spriteFrame.')


def check_screen(frame, sample, textures, required=None, *, matched_assets=None, sheets=None):
    if "screen_sprites" not in sample and textures:
        raise ValueError("Rebuild GenesisPlayer for screen sprite diagnostics before verifying this project.")
    items = sample.get("screen_sprites", [])
    submitted = [s for s in items if s["status"] == "submitted"]
    logical = sample.get("logical_size", frame.size)
    if len(logical) != 2 or not all(type(v) in (float, int) and v > 0 and math.isfinite(v) for v in logical):
        raise ValueError("Invalid Player logical viewport.")
    submitted.extend(_ui_images(sample, textures, logical))
    phase = (sample.get("snapshot") or {}).get("phase")
    overlay = phase in ("title", "menu", "pause", "paused", "over", "victory", "defeat", "win", "lose")
    if required and overlay:
        raise ValueError("End the playtest during active gameplay so generated artwork can be checked.")
    if not items and not submitted and not required:
        return {}
    failed = [s for s in items if s["status"] in ("invalid_size", "not_submitted")]
    if failed:
        first = failed[0]
        raise ValueError(f"Screen sprite entity {first['id']}: {first['status']}. Check the texture and "
                         "set size to a positive numeric width. Hide unused sprites with visible=false.")
    # A pooled, inactive effect may be offscreen; a whole authored scene may not.
    if not submitted and any(s["asset"] in textures for s in items):
        raise ValueError("No screen sprite reached the viewport. Check top-left screen_position, size and tint alpha.")
    stats = dict(sprites_submitted=len(submitted), sprites_probed=0, sprites_matched=0)
    rgb = frame if frame.mode == "RGB" else frame.convert("RGB")
    # Give planned assets priority over decorations and try a second instance
    # if the first is clipped. Bound the total work independently of particle count.
    required = required or {}
    planned = {Path(rel).name for group in required.values() for rel in group}
    groups = {}
    for item in submitted:
        name = item["asset"]
        if textures.get(name):
            if sheets and name in sheets:
                _check_cell(item, sheets[name])
            groups.setdefault(name, []).append(item)
    matched, foreground = set(), set()
    for name in sorted(groups, key=lambda n: n not in planned)[:16]:
        probed = probed_full = False
        for item in groups[name][:2]:
            x, y, w, h = item["rect"]
            if item.get("preserve_aspect"):
                # Match UILayout's centered fit using the full texture before UV cropping.
                with Image.open(textures[name], formats=["PNG"]) as source:
                    scale = min(w / source.width, h / source.height)
                    fw, fh = source.width * scale, source.height * scale
                x, y, w, h = x + (w-fw)/2, y + (h-fh)/2, fw, fh
                item["rect"] = [x, y, w, h]
            full = abs(w / logical[0] - 1) < .01 and abs(h / logical[1] - 1) < .01 and not item["rotation"]
            if full and not overlay and len(groups[name]) == 1:
                coverage = max(0, min(x + w, logical[0]) - max(0, x)) * max(0, min(y + h, logical[1]) - max(0, y))
                if coverage < w * h * .5:
                    raise ValueError("Most of a viewport-sized sprite is offscreen. screen_position is the top-left; "
                                     "place a full background at [0,0,0].")
            ratio = _match(rgb, item, textures[name], logical)
            if ratio is None:
                continue
            probed = True
            probed_full |= full
            if not full:
                foreground.add(name)
            if ratio >= (.25 if full else .10):
                matched.add(name)
                break
        stats["sprites_probed"] += int(probed)
        if probed_full and name not in matched and not overlay:
            raise ValueError("Submitted full-screen art is missing from the capture. Check opaque overlays, "
                             "background z_index and the final playtest actions.")
    for role, paths in required.items():
        if not any(Path(path).name in matched for path in paths):
            kind, _, detail = role.partition(" ")
            raise ValueError(f"No generated {kind} reached the gameplay viewport with matching PNG pixels"
                             f"{' ' + detail if detail else ''}. "
                             "Check clipping, opacity, UVs and occlusion. Rebuild Player for GameUI UV/tint metadata.")
    if foreground and not matched.intersection(foreground) and not overlay:
        raise ValueError("No sampled foreground sprite matches the gameplay capture. Check z_index, opaque "
                         "panels, and end the playtest with the actors visible.")
    stats["sprites_matched"] = len(matched)
    if matched_assets is not None:
        matched_assets.update(matched)
    return stats
