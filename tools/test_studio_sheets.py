"""Generated fixtures only: no provider, project or theme assumptions."""

from pathlib import Path
import tempfile
import unittest

from PIL import Image, ImageDraw

import genesis_asset_hub as hub
import studio_checks as checks


def grid(cols, rows, matte=None):
    image = Image.new("RGBA", (101 * cols + 9, 107 * rows + 5), matte)
    draw = ImageDraw.Draw(image)
    for i in range(cols * rows):
        x, y = 51 + 101 * (i % cols), 54 + 107 * (i // cols)
        shade = (40 + 22 * i, 20, 80, 255)
        draw.ellipse((x - 28, y - 29, x + 28, y + 29), shade)
        draw.ellipse((x - 8, y - 8, x + 8, y + 8), "white")
    return image


def faint_strip(count=6, *, dark=False, aligned=False):
    """Opaque low-contrast poses, fading across the sheet with slight background noise."""
    base, sign = (4, 1) if dark else (251, -1)
    width, height = (128 * count, 128) if aligned else (128 * count + 11, 195)
    image = Image.new("RGB", (width, height), (base,) * 3)
    draw = ImageDraw.Draw(image)
    for x in range(0, width, 7):
        draw.line((x, 0, x, height - 1), fill=(base + 1, base - 1, base))
    for i in range(count):
        x, y = 64 + 128 * i, height // 2
        peak = 60 - 48 * i // (count - 1)
        for r in range(44, 0, -1):
            value = base + sign * (3 + peak * (44 - r) // 44)
            draw.ellipse((x-r, y-r, x+r, y+r), fill=(value,) * 3)
    # A one-pixel hole through a pose must not split it into two frames.
    draw.line((x, y-44, x, y+44), fill=(base,) * 3)
    return image


class SheetTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "poses.png"

    def pack(self, image, frames, **kwargs):
        image.save(self.path)
        return hub.normalize_external_png(self.path, frames * 64, 64, "sprite", frames, **kwargs)

    def test_mixed_frame_counts_orders_and_native_alpha(self):
        for cols, rows in ((1, 2), (3, 1), (2, 2), (5, 1), (3, 2), (7, 1), (4, 2)):
            count = cols * rows
            with self.subTest(cols=cols, rows=rows):
                result = self.pack(grid(cols, rows), count)
                result.save(self.path)
                checks._check_asset_image(self.path, dict(kind="sprite", frames=count, width=64 * count, height=64))
                for i in range(count):
                    self.assertEqual(result.getpixel((i * 64, 32))[3], 0)
                    self.assertAlmostEqual(result.getpixel((i * 64 + 14, 32))[0], 40 + 22 * i, delta=2)

    def test_baked_checker_preserves_white_inside_contour(self):
        src = grid(4, 1)
        matte = Image.new("RGB", src.size, "white")
        draw = ImageDraw.Draw(matte)
        for x in range(0, src.width, 12):
            for y in range(0, src.height, 12):
                if (x + y) % 24:
                    draw.rectangle((x, y, x + 11, y + 11), (232, 232, 232))
        matte.paste(src, mask=src.getchannel("A"))
        result = self.pack(matte, 4)
        for i in range(4):
            self.assertEqual(result.getpixel((64 * i + 32, 32)), (255, 255, 255, 255))
            self.assertEqual(result.getpixel((64 * i + 2, 32))[3], 0)
        self.assertEqual(result.getextrema()[3], (0, 255))

    def test_shared_scale_and_vertical_motion(self):
        src = Image.new("RGB", (407, 185), "white")
        draw = ImageDraw.Draw(src)
        draw.rectangle((55, 30, 114, 89), "purple")
        draw.rectangle((235, 90, 264, 119), "orange")
        result = self.pack(src, 2)
        a, b = (result.crop((i, 0, i + 64, 64)).getchannel("A").point(lambda v: 255 if v >= 128 else 0).getbbox()
                for i in (0, 64))
        self.assertLess(a[1], b[1])
        self.assertAlmostEqual(a[2] - a[0], 2 * (b[2] - b[0]), delta=1)
        self.assertAlmostEqual(a[2] - a[0], a[3] - a[1], delta=1)

    def test_detached_details_stay_with_their_pose(self):
        for cols, rows, matte in ((6, 1, "white"), (1, 3, None), (2, 2, None)):
            with self.subTest(cols=cols, rows=rows):
                source = grid(cols, rows, matte)
                draw = ImageDraw.Draw(source)
                # A green accent left of pose one and a red one above it.
                draw.rectangle((11, 51, 17, 57), fill="lime")
                draw.rectangle((48, 13, 54, 19), fill="red")
                count = cols * rows
                result = self.pack(source, count)
                result.save(self.path)
                checks._check_asset_image(self.path, dict(kind="sprite", frames=count, width=64 * count, height=64))
                green = result.getchannel("G")
                for i in range(count):
                    cell = green.crop((64 * i, 0, 64 * (i + 1), 64))
                    # Look only at the left margin, outside the white highlight.
                    self.assertEqual(cell.crop((0, 0, 15, 64)).getextrema()[1] > 200, i == 0)
                self.assertGreater(result.crop((0, 0, 64, 13)).getchannel("R").getextrema()[1], 200)

    def test_nearby_full_poses_and_ambiguous_details_are_not_combined(self):
        for spans in ([(10, 66), (71, 127), (175, 231)],  # two close full-sized poses
                      [(10, 66), (73, 78), (87, 143)],   # small mark between similar gaps
                      [(0, 6), (11, 67), (175, 231)]):  # clipped detached detail
            source = Image.new("RGBA", (255, 120))
            for left, right in spans:
                ImageDraw.Draw(source).rectangle((left, 28, right, 80), fill="orange")
            with self.subTest(spans=spans), self.assertRaisesRegex(hub._ProviderError, "sheet_layout"):
                self.pack(source, 2)

    def test_ambiguous_or_clipped_sheets_are_not_guessed(self):
        crossing = grid(2, 1)
        ImageDraw.Draw(crossing).line((51, 54, 152, 54), "black", width=2)
        clipped = grid(2, 1)
        ImageDraw.Draw(clipped).rectangle((0, 30, 51, 55), "black")
        for source in (grid(3, 1), grid(1, 1), crossing, clipped, Image.new("RGB", (260, 245), "white")):
            with self.assertRaisesRegex(hub._ProviderError, "sheet_layout"):
                self.pack(source, 2)
        with self.assertRaisesRegex(hub._ProviderError, "sheet_layout"):
            self.pack(grid(2, 1, "white"), 2, remove_bg=False)

    def test_exact_native_strip_is_unchanged(self):
        image = Image.new("RGBA", (192, 64))
        ImageDraw.Draw(image).rectangle((15, 15, 35, 60), (0, 30, 0, 170))
        self.assertEqual(image.tobytes(), self.pack(image, 3).tobytes())

    def test_soft_matte_preserves_fade_across_poses(self):
        for count, dark, aligned in ((6, False, False), (3, True, True), (2, True, False)):
            with self.subTest(count=count, dark=dark, aligned=aligned):
                result = self.pack(faint_strip(count, dark=dark, aligned=aligned), count)
                result.save(self.path)
                hub.finish_image(self.path, "sprite", True)
                checks._check_asset_image(self.path, dict(kind="sprite", width=64 * count, height=64, frames=count))
                alpha = result.getchannel("A")
                mass = []
                for i in range(count):
                    cell = alpha.crop((64 * i, 0, 64 * (i+1), 64))
                    self.assertEqual(cell.getpixel((0, 32)), 0)
                    self.assertGreater(sum(cell.histogram()[16:240]), 30)
                    mass.append(sum(a * n for a, n in enumerate(cell.histogram())))
                self.assertGreater(mass[0], mass[-1] * 1.3)

    def test_soft_matte_grid_and_aligned_motion(self):
        strip = faint_strip(4, aligned=True)
        grid_image = Image.new("RGB", (256, 256))
        grid_image.paste(strip.crop((0, 0, 256, 128)))
        grid_image.paste(strip.crop((256, 0, 512, 128)), (0, 128))
        result = self.pack(grid_image, 4)
        result.save(self.path)
        checks._check_asset_image(self.path, dict(kind="sprite", width=256, height=64, frames=4))
        with self.assertRaisesRegex(hub._ProviderError, "sheet_layout"):
            self.pack(grid_image, 4, remove_bg=False)

        motion = Image.new("RGB", (128, 64), "white")
        draw = ImageDraw.Draw(motion)
        for x in (12, 64 + 46):
            draw.ellipse((x, 20, x + 10, 40), fill=(235, 240, 255))
        alpha = self.pack(motion, 2).getchannel("A")
        self.assertEqual(alpha.getbbox(), (12, 20, 121, 41))
        self.assertEqual(self.pack(motion, 2, remove_bg=False).getchannel("A").getextrema(), (255, 255))

    def test_soft_matte_still_requires_clear_separation_and_complete_poses(self):
        touching = faint_strip(2)
        ImageDraw.Draw(touching).line((64, 97, 192, 97), fill=(240, 240, 240))
        clipped = faint_strip(2)
        ImageDraw.Draw(clipped).rectangle((0, 90, 64, 102), fill=(240, 240, 240))
        for image in (faint_strip(3), touching, clipped):
            with self.assertRaisesRegex(hub._ProviderError, "sheet_layout"):
                self.pack(image, 2)
