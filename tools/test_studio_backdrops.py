"""Offline, in-memory contracts for the Studio wood background."""

import unittest

import numpy as np

if __package__:
    from .studio_backdrops import wood_backdrop
else:
    from studio_backdrops import wood_backdrop


BRIEF = ("深棕色木板拼接的街机舞台背景，细腻自然木纹，四周柔和暗角，"
         "中央干净明亮，少量青绿色装饰，正视构图，无水果、无文字、无界面。")


class WoodBackdropTest(unittest.TestCase):
    def test_other_scenes_pass_through(self):
        for prompt in ("", "森林里的树木和灌木", "木星星空", "街机霓虹城市，青绿色装饰",
                       "石墙背景，不要木纹", "misty woods", "woodland at night",
                       "Hollywood skyline", "metal stage without wooden boards"):
            with self.subTest(prompt=prompt):
                self.assertIsNone(wood_backdrop(prompt, 640, 360))

    def test_repeatable_and_prompt_specific(self):
        original = wood_backdrop(BRIEF, 640, 360)
        self.assertEqual((original.mode, original.size), ("RGBA", (640, 360)))
        self.assertEqual(original.getchannel("A").getextrema(), (255, 255))
        other = wood_backdrop("Dark wooden planks with teal inlays", 640, 360)
        self.assertNotEqual(original.tobytes(), other.tobytes())
        self.assertEqual(original.tobytes(), wood_backdrop(BRIEF, 640, 360).tobytes())

    def test_warm_quiet_center_with_directional_grain(self):
        image = wood_backdrop(BRIEF, 640, 360)
        r, g, b, _ = np.asarray(image)[100:260, 200:440].mean(axis=(0, 1))
        self.assertGreater(r, g + 30)
        self.assertGreater(g, b + 15)
        luma = np.asarray(image.convert("L"), dtype=np.float32)
        center = luma[100:260, 200:440]
        for edge in (luma[:32], luma[-32:], luma[:, :56], luma[:, -56:]):
            self.assertGreater(center.mean(), edge.mean() + 20)
        self.assertLess(center.std(), 16)
        # Inside the central board, not across the seams: fibres run left to right.
        grain = luma[156:204, 160:480]
        self.assertGreater(grain.std(), 3)
        dx = np.abs(np.diff(grain, axis=1)).mean()
        dy = np.abs(np.diff(grain, axis=0)).mean()
        self.assertGreater(dy, dx * 1.4)

    def test_inlays_are_optional_and_confined_to_corners(self):
        for prompt, decorated in ((BRIEF, True), ("WALNUT STAGE, turquoise accents", True),
                                  ("wood grain, no teal", False), ("浅色实木地板", False)):
            with self.subTest(prompt=prompt):
                rgb = np.asarray(wood_backdrop(prompt, 640, 360))
                teal = (rgb[:, :, 1] > rgb[:, :, 0]) & (rgb[:, :, 2] > rgb[:, :, 0])
                self.assertFalse(teal[65:-65].any() or teal[:, 96:-96].any())
                self.assertLess(teal.mean(), 0.015)
                self.assertEqual(bool(teal.any()), decorated)

    def test_output_bounds(self):
        image = wood_backdrop("oak planks", 321, 181)
        self.assertEqual(image.size, (321, 181))
        self.assertEqual(image.getchannel("A").getextrema(), (255, 255))
        for size in ((0, 360), (640, -1), (4097, 360), (640, 1000000)):
            with self.subTest(size=size), self.assertRaises(ValueError):
                wood_backdrop("木质舞台", *size)


if __name__ == "__main__":
    unittest.main()
