"""Compare the shared playfield at 960x540, including the browser canvas."""
from pathlib import Path
import sys
from PIL import Image, ImageChops, ImageStat

root = Path(sys.argv[1])
playfield = (80, 110, 880, 490)
for scene in ("hybrid_rt", "hybrid_rt-compare", "hybrid_rt-moved", "flappy_bird", "gomoku"):
    def load(name):
        with Image.open(root / f"{name}-{scene}.png") as image:
            if image.size != (960, 540):
                raise ValueError(f"{name}/{scene}: expected 960x540, got {image.size}")
            return image.convert("RGB").crop(playfield)
    reference = load("metal")
    for backend in ("gl", "vulkan", "metal", "webgpu", "browser"):
        image = load(backend)
        if max(ImageStat.Stat(image).stddev) < 12:
            raise ValueError(f"{backend}/{scene}: blank or nearly uniform output")
        diff = ImageStat.Stat(ImageChops.difference(reference, image))
        error = sum(diff.mean) / 3
        print(f"{backend:8} {scene:12}  mean RGB difference {error:.4f}/255")
        if error > 3:
            raise ValueError(f"{backend}/{scene}: playfield differs from Metal")
    if scene in ("flappy_bird", "gomoku"):
        before = load("browser")
        with Image.open(root / f"browser-{scene}-play.png") as shot:
            after = shot.convert("RGB").crop(playfield)
        if ImageChops.difference(before, after).getbbox() is None:
            raise ValueError(f"browser/{scene}: no visible response to input")

# Check the board alone so button hover or changing HUD text cannot mask a broken hit test.
board = (75, 45, 535, 495)
def board_image(suffix):
    with Image.open(root / f"browser-gomoku{suffix}.png") as shot:
        return shot.convert("RGB").crop(board)
empty = board_image("")
if ImageChops.difference(empty, board_image("-play")).getbbox() is None:
    raise ValueError("browser/gomoku: placing a stone did not change the board")
if ImageChops.difference(empty, board_image("-restart")).getbbox() is not None:
    raise ValueError("browser/gomoku: restart did not restore the empty board")

for effect in ("shadows", "ao", "reflections", "gi", "denoise"):
    with Image.open(root / "browser-hybrid_rt.png") as ref, Image.open(root / f"browser-hybrid_rt-without-{effect}.png") as changed:
        diff = ImageChops.difference(ref.convert("RGB").crop(playfield), changed.convert("RGB").crop(playfield))
        mean = sum(ImageStat.Stat(diff).mean) / 3
        print(f"browser  disable {effect:12} mean RGB change {mean:.4f}/255")
        if mean < 0.01:
            raise ValueError(f"browser/hybrid_rt: {effect} had no measurable effect")


def image_change(a, b, region):
    with Image.open(a) as first, Image.open(b) as second:
        diff = ImageChops.difference(first.convert("RGB").crop(region), second.convert("RGB").crop(region))
        return sum(ImageStat.Stat(diff).mean) / 3

for backend in ("gl", "vulkan", "metal", "webgpu", "browser"):
    base = root / f"{backend}-hybrid_rt.png"
    split = root / f"{backend}-hybrid_rt-compare.png"
    moved = root / f"{backend}-hybrid_rt-moved.png"
    if image_change(base, split, (80, 145, 470, 465)) < 0.5:
        raise ValueError(f"{backend}: raster comparison has no effect")
    if image_change(base, split, (490, 145, 880, 465)) > 0.05:
        raise ValueError(f"{backend}: comparison changed the hybrid side")
    if image_change(base, moved, playfield) < 1:
        raise ValueError(f"{backend}: instance refit did not change the image")

# Inspect the scene outside the editor. A click must reproduce the CLI comparison.
region = (80, 145, 470, 465)
for suffix in ("", "-compare"):
    editor = root / f"browser-hybrid_rt-editor{suffix}.png"
    reference = root / f"browser-hybrid_rt{suffix}.png"
    if image_change(editor, reference, region) > 0.1:
        raise ValueError(f"browser/hybrid_rt: editor did not produce expected lighting {suffix or 'on entry'}")
