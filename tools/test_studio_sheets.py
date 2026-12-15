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
