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
    """Index authored PNGs from the isolated, path-checked entry scene, never IPC paths."""
    manifest = json.loads((project / "genesis.project.json").read_text(encoding="utf-8"))
    root = project / manifest.get("asset_root", ".")
    scene = root / manifest["entry_scene"]
    if not scene.is_file():
        return {}
    textures = {Path(rel).name: root / rel for group in (required or {}).values() for rel in group
                if (root / rel).resolve().is_relative_to(project.resolve()) and (root / rel).is_file()}
    for node in json.loads(scene.read_text(encoding="utf-8")).get("entities", []):
        if not isinstance(node, dict) or not isinstance(node.get("components"), dict):
            continue
        for name, sprite in scene_media(node["components"]):
            if name in ("video", "video_player") or not sprite.get("screen_space", True):
                continue
            rel = sprite.get("texture", sprite.get("atlas"))
            if not isinstance(rel, str) or not rel.lower().endswith(".png"):
                continue
            path = root / rel
            if not path.resolve().is_relative_to(project.resolve()) or not path.is_file():
                continue
            # The Player deliberately strips absolute paths. Do not guess which
            # image was drawn if multiple directories have the same basename.
            if textures.setdefault(path.name, path) != path:
                textures[path.name] = None
    return textures


def _match(frame, sprite, path, logical):
    """Probe opaque pixels of the submitted UV region, including flips and frame selection.

    Return None for ambiguous cases. Clip before sampling so a very large or
    partially offscreen quad never allocates a sprite-sized bitmap.
    """
    if (not path or sprite.get("rotation") or sprite.get("tint") != [1, 1, 1, 1]
            or not sprite.get("uv") or path.stat().st_size > 8 * 1024 * 1024):
        return None
    x, y, w, h = sprite["rect"]
    sx, sy = frame.width / logical[0], frame.height / logical[1]
    x, y, w, h = x * sx, y * sy, w * sx, h * sy
    left, top = max(0, math.ceil(x)), max(0, math.ceil(y))
    right, bottom = min(frame.width, math.floor(x + w)), min(frame.height, math.floor(y + h))
    if right - left < 4 or bottom - top < 4:
        return None
    with Image.open(path, formats=["PNG"]) as source:
        if source.width * source.height > 4 * 1024 * 1024:
            return None
        u, v, u1, v1 = sprite["uv"]
        du, dv = (u1 - u) * source.width / w, (v1 - v) * source.height / h
        # PIL and the renderer both sample at pixel centres.
        transform = (du, 0, u * source.width + (left - x) * du,
                     0, dv, v * source.height + (top - y) * dv)
        expected = source.convert("RGBA").transform(
            (right - left, bottom - top), Image.Transform.AFFINE, transform, Image.Resampling.BILINEAR)
    opaque = expected.getchannel("A").point(lambda a: 255 if a >= 240 else 0)
    count = opaque.histogram()[255]
    if count < 16:
        return None
    # Allow texture filtering, quantization and partial occlusion by effects/UI.
    actual = frame.crop((left, top, right, bottom))
    r, g, b = ImageChops.difference(expected.convert("RGB"), actual).split()
    errors = ImageChops.lighter(ImageChops.lighter(r, g), b)
    fraction = sum(errors.histogram(opaque)[:33]) / count
    # A uniform cover can still match all the black outlines of a detailed
    # sprite. Do not count that coincidence as evidence of the subject.
    if fraction < .5 and all(low == high for low, high in actual.getextrema()):
        return 0.0
    return fraction


def _check_roles(sample, submitted, required, logical):
    # Screen components and GameUI images are separate rendering paths.
    assets = {s["asset"] for s in submitted}
    for widget in sample.get("ui_widgets", []):
        if widget.get("kind") != "image" or not widget.get("label"):
            continue
        x, y, w, h = (widget.get(k, 0) for k in ("x", "y", "w", "h"))
        if w > 0 and h > 0 and x < logical[0] and y < logical[1] and x + w > 0 and y + h > 0:
            assets.add(Path(widget["label"]).name)
    for role, names in required.items():
        if not any(Path(name).name in assets for name in names):
            raise ValueError(f"No generated {role} reached the gameplay viewport. Check visibility, texture "
                             "binding and top-left coordinates; finish test inputs during active play.")


def check_screen(frame, sample, textures, required=None):
    if "screen_sprites" not in sample and textures:
        raise ValueError("Rebuild GenesisPlayer for screen sprite diagnostics before verifying this project.")
    items = sample.get("screen_sprites", [])
    submitted = [s for s in items if s["status"] == "submitted"]
    logical = sample.get("logical_size", frame.size)
    phase = (sample.get("snapshot") or {}).get("phase")
    overlay = phase in ("title", "menu", "pause", "paused", "over", "victory", "defeat", "win", "lose")
    if required:
        if overlay:
            raise ValueError("End the playtest during active gameplay so generated artwork can be checked.")
        _check_roles(sample, submitted, required, logical)
    if not items:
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
    if not textures or not submitted:
        return stats
    rgb = frame.convert("RGB")
    actors = []
    # Probe one instance per image, bounded independently of particle count.
    seen = set()
    for item in submitted:
        name = item["asset"]
        if name in seen or not textures.get(name) or len(seen) >= 16:
            continue
        seen.add(name)
        x, y, w, h = item["rect"]
        full = abs(w / logical[0] - 1) < .01 and abs(h / logical[1] - 1) < .01 and not item["rotation"]
        if full and not overlay:
            coverage = max(0, min(x + w, logical[0]) - max(0, x)) * max(0, min(y + h, logical[1]) - max(0, y))
            if coverage < w * h * .5 and sum(s["asset"] == name for s in submitted) == 1:
                raise ValueError("Most of a viewport-sized sprite is offscreen. screen_position is the top-left; "
                                 "place a full background at [0,0,0].")
        ratio = _match(rgb, item, textures[name], logical)
        if ratio is None:
            continue
        # A thin strip behind the HUD is not a visible full-screen scene.
        # Smaller overlapping actors can legitimately be mostly occluded.
        matched = ratio >= (.25 if full else .10)
        stats["sprites_probed"] += 1
        stats["sprites_matched"] += int(matched)
        if full and not matched and not overlay:
            raise ValueError("Submitted full-screen art is missing from the capture. Check opaque overlays, "
                             "background z_index and the final playtest actions.")
        if not full:
            actors.append(matched)
    if actors and not any(actors) and not overlay:
        raise ValueError("No sampled foreground sprite matches the gameplay capture. Check z_index, opaque "
                         "panels, and end the playtest with the actors visible.")
    return stats
