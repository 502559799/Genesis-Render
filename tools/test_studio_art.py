"""Studio image generation contracts. No local provider files, network or GPU."""

import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from PIL import Image, ImageDraw, PngImagePlugin

if __package__:
    from .genesis_mcp_server import GenesisMcpServer, asset_hub as hub
    from .studio_checks import AssetPlanError, generate_assets
else:
    from genesis_mcp_server import GenesisMcpServer, asset_hub as hub
    from studio_checks import AssetPlanError, generate_assets


SPRITE = dict(kind="sprite", path="textures/actor.png", prompt="cloud courier", frames=2)
SCENE = dict(kind="background", path="textures/port.png", prompt="neon port")
CHIME = dict(kind="sfx", path="audio/chime.wav")


class StudioArtTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.project = Path(tmp.name)
        self.server = GenesisMcpServer()
        self.addCleanup(self.server.shutdown)
        self.progress = []
        self.config = self.mock(patch.object(hub, "_load_external_provider_cfg",
                                             return_value=dict(cmd=["mock-image"], capability="art", max_credits=7)))
        self.cli = self.mock(patch.object(hub, "_run_external_provider"))
        network = self.mock(patch("urllib.request.urlopen"))
        self.addCleanup(network.assert_not_called)
        self.mock(patch.dict(os.environ, GENESIS_IMAGE_PROVIDER="external", GENESIS_IMAGE_API_URL="invalid",
                             GENESIS_IMAGE_API_KEY="dummy"))

    def mock(self, patcher):
        self.addCleanup(patcher.stop)
        return patcher.start()

    def generate(self, requests, **kwargs):
        return generate_assets(self.server, self.project, requests, self.progress.append, **kwargs)

    def test_host_only_opt_in_before_any_work(self):
        for invalid in ("auto", "remote", None, False, []):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "provider"):
                self.generate([], provider=invalid)
        for extra in (dict(provider="external"), dict(url="invalid"), dict(cmd=[]), dict(capability="other"),
                      dict(max_credits=99), dict(prompt="\0"), dict(prompt="https://invalid"), dict(frames=9)):
            with self.subTest(extra=extra), self.assertRaises(AssetPlanError):
                self.generate([SCENE, dict(SPRITE, **extra)], provider="external")
        self.assertEqual(self.progress, [])
        self.generate([SPRITE, SCENE])
        self.generate([CHIME], provider="external")
        self.config.assert_not_called()
        self.cli.assert_not_called()

    def test_local_silhouettes_and_animation(self):
        masks = set()
        prompts = ("星际飞船", "狐狸", "机器人", "slime", "moth", "knight", "coin", "水晶", "card", "火花特效")
        for i, prompt in enumerate(prompts):
            with self.subTest(prompt=prompt):
                item = dict(SPRITE, path=f"textures/actor{i}.png", prompt=prompt, frames=8)
                path, = self.generate([item])
                with Image.open(self.project / path) as sheet:
                    self.assertEqual((sheet.format, sheet.size), ("PNG", (512, 64)))
                    frames = [sheet.crop((x, 0, x + 64, 64)) for x in range(0, 512, 64)]
                    masks.add(frames[0].getchannel("A").tobytes())
                    self.assertEqual(len({cell.tobytes() for cell in frames}), 8)
                    for frame in frames:
                        x0, y0, x1, y1 = frame.getbbox()
                        self.assertTrue(0 < x0 < x1 < 64 and 0 < y0 < y1 < 64)
                    repeat = hub._synthesize_procedural_image(prompt, 512, 64, frames=8)
                    self.assertEqual(sheet.tobytes(), repeat.tobytes())
        self.assertEqual(len(masks), len(prompts))

    def test_multi_level_budget_and_existing_sheet_specs(self):
        from studio_agent import existing_sheet_specs

        actors = [dict(SPRITE, path=f"textures/actor{i}.png", frames=8) for i in range(5)]
        levels = [dict(SCENE, path=f"textures/level{i}.png", prompt=theme)
                  for i, theme in enumerate(("forest", "city", "sea"))]
        with self.assertRaisesRegex(AssetPlanError, "4 external images"):
            self.generate(actors, provider="external")
        with self.assertRaisesRegex(AssetPlanError, "8 requests"):
            self.generate(actors + levels + [CHIME])
        self.cli.assert_not_called()
        self.assertEqual(len(self.generate(actors + levels)), 8)
        files = {"main.lua": """local hero = 'textures/actor3.png'; local bg = "textures/level2.png" """}
        info, = existing_sheet_specs(self.project, files)
        self.assertEqual((info["path"], info["frames"], info["frame_width"]), ("textures/actor3.png", 8, 64))
        # The previous Studio generator placed some heads on the top edge.
        path = self.project / info["path"]
        with Image.open(path) as old:
            pixels = old.convert("RGBA")
        pixels.putpixel((32, 0), (255, 255, 255, 255))
        pixels.save(path)
        self.assertEqual(existing_sheet_specs(self.project, files), [info])
        pixels.putpixel((64, 32), (255, 255, 255, 255))
        pixels.save(path)
        self.assertFalse(existing_sheet_specs(self.project, files))

    def test_local_scenes_are_opaque_and_distinct(self):
        scenes = set()
        for i, prompt in enumerate(("city", "森林", "ocean", "沙漠", "星空")):
            path, = self.generate([dict(SCENE, path=f"textures/view{i}.png", prompt=prompt)])
            with Image.open(self.project / path) as image:
                self.assertEqual(image.size, (640, 360))
                self.assertEqual(image.getchannel("A").getextrema(), (255, 255))
                self.assertGreater(len(image.getcolors(65536)), 35)
                scenes.add(image.convert("L").tobytes())
        self.assertEqual(len(scenes), 5)

    def test_every_local_frame_count_has_clear_margins(self):
        for count in range(1, 9):
            for prompt in ("狐", "hero", "slime", "drone", "ship", "moth", "gem", "card", "coin", "burst"):
                with self.subTest(count=count, prompt=prompt):
                    image = hub._synthesize_procedural_image(prompt, 64 * count, 64, frames=count)
                    self.assertEqual(image.size, (64 * count, 64))
                    for x in range(0, image.width, 64):
                        x0, y0, x1, y1 = image.crop((x, 0, x + 64, 64)).getbbox()
                        self.assertTrue(0 < x0 < x1 < 64 and 0 < y0 < y1 < 64)

    def test_external_cli_one_call_per_image_preserves_alpha_and_caps_cost(self):
        def provider(cmd, args, timeout):
            self.assertEqual(cmd, ["mock-image"])
            self.assertEqual(args[0], "gen-image")
            self.assertEqual(args[args.index("--capability") + 1], "art")
            # The CLI polls for up to 240s after submission and can still need a
            # 45s detail query plus a 90s download.
            self.assertGreater(timeout, 240 + 45 + 90)
            self.assertLessEqual(timeout, 600)
            prompt = args[args.index("--prompt") + 1]
            if "courier" in prompt:
                self.assertIn("2 evenly spaced poses", prompt)
                self.assertEqual(args[args.index("--max-credits") + 1], "7")
                image = Image.new("RGBA", (256, 128))
                draw = ImageDraw.Draw(image)
                draw.ellipse((25, 25, 95, 95), "black")
                draw.ellipse((153, 15, 223, 85), "black")
                self.config.return_value["max_credits"] = 999
            else:
                self.assertIn("640x360", prompt)
                self.assertEqual(args[args.index("--max-credits") + 1], "30")
                image = Image.new("RGB", (768, 512), "blue")
                ImageDraw.Draw(image).rectangle((70, 100, 512, 310), "yellow")
            meta = PngImagePlugin.PngInfo()
            meta.add_text("comment", "private-response")
            image.save(args[args.index("--out") + 1], pnginfo=meta)
            return dict(ok=True, provider="private-response", path="ignored")

        self.cli.side_effect = provider
        paths = self.generate([SPRITE, CHIME, SCENE], provider="external")
        self.assertEqual(self.cli.call_count, 2)
        self.assertEqual(paths, [item["path"] for item in (SPRITE, CHIME, SCENE)])
        self.assertNotIn("private-response", str(self.progress))
        self.assertNotIn("courier", str(self.progress))
        self.assertEqual((self.project / paths[1]).read_bytes()[:4], b"RIFF")
        with Image.open(self.project / paths[0]) as sheet:
            self.assertEqual(sheet.size, (128, 64))
            self.assertEqual(sheet.getpixel((30, 30)), (0, 0, 0, 255))
            self.assertNotIn("comment", sheet.info)
        with Image.open(self.project / paths[2]) as background:
            self.assertEqual(background.size, (640, 360))
        self.assertFalse((self.project / ".genesis-studio").exists())

    def test_external_matte_is_removed(self):
        def provider(cmd, args, timeout):
            image = Image.new("RGB", (64, 64), "white")
            ImageDraw.Draw(image).ellipse((8, 10, 56, 58), "navy")
            image.save(args[args.index("--out") + 1])
            return dict(ok=True)

        self.cli.side_effect = provider
        path, = self.generate([dict(SPRITE, frames=1)], provider="external")
        with Image.open(self.project / path) as sprite:
            self.assertEqual(sprite.getpixel((0, 0))[3], 0)
            self.assertEqual(sprite.getpixel((32, 32))[3], 255)

    def test_missing_or_invalid_config_never_uses_http_or_fallback(self):
        for config in (None, dict(cmd=["mock-image"], max_credits=0), dict(cmd=["mock-image"], max_credits=True)):
            self.config.return_value = config
            with self.assertRaisesRegex(ValueError, "External image"):
                self.generate([SPRITE], provider="external")
        self.cli.assert_not_called()
        self.assertEqual(list(self.project.iterdir()), [])

    def test_provider_errors_are_private_and_do_not_trigger_repairs_or_publish(self):
        for response in (RuntimeError("private-response"), dict(ok=False, errors=["private-response"]),
                         dict(ok=True, provider="procedural"), dict(ok=True, fallback=True)):
            self.cli.side_effect = [response]
            with self.subTest(response=response), self.assertRaises(ValueError) as caught:
                self.generate([CHIME, SPRITE], provider="external")
            self.assertNotIsInstance(caught.exception, AssetPlanError)
            self.assertNotIn("private-response", str(caught.exception) + str(self.progress))
            self.assertEqual(list(self.project.iterdir()), [])
            self.cli.assert_called_once()
            self.cli.reset_mock()
        server = Mock()
        for response in (RuntimeError("private-response"), dict(ok=False, output="private-response"),
                         dict(ok=True, provider="procedural"), dict(ok=True, provider="external", fallback=True)):
            server.call_tool.side_effect = [response]
            with self.assertRaisesRegex(ValueError, "External image") as caught:
                generate_assets(server, self.project, [SPRITE], self.progress.append, provider="external")
            self.assertNotIn("private-response", str(caught.exception) + str(self.progress))

    def test_invalid_provider_png_is_rejected_before_normalizing(self):
        def provider(cmd, args, timeout):
            path = Path(args[args.index("--out") + 1])
            if case == "size":
                with path.open("wb") as out:
                    out.truncate(8 * 1024 * 1024 + 1)
            elif case == "jpeg":
                Image.new("RGB", (128, 64)).save(path, "JPEG")
            elif case == "square":
                Image.new("RGBA", (128, 128)).save(path)
            elif case == "tiny":
                Image.new("RGBA", (2, 1)).save(path)
            elif case == "animated":
                Image.new("RGB", (128, 64)).save(
                    path, save_all=True, append_images=[Image.new("RGB", (128, 64), "red")])
            elif case == "link":
                path.symlink_to(self.project / "missing.png")
            return dict(ok=True)

        self.cli.side_effect = provider
        for case in ("missing", "link", "size", "jpeg", "square", "tiny", "animated"):
            with self.subTest(case=case), self.assertRaisesRegex(ValueError, "External image"):
                self.generate([SPRITE], provider="external")
            self.assertEqual(list(self.project.iterdir()), [])

    def test_final_file_not_provider_metadata_must_match_contract(self):
        def render(name, args):
            image.save(args["out_path"], encoding)
            return dict(ok=True, provider="external", width=args["width"], height=args["height"])

        server = Mock()
        server.call_tool.side_effect = render
        blank_cell = Image.new("RGBA", (128, 64))
        ImageDraw.Draw(blank_cell).rectangle((8, 8, 50, 50), "yellow")
        repeated = blank_cell.copy()
        repeated.paste(blank_cell.crop((0, 0, 64, 64)), (64, 0))
        crossing = blank_cell.copy()
        ImageDraw.Draw(crossing).ellipse((35, 9, 90, 49), "blue")
        for item, image, encoding in (
            (SPRITE, Image.new("RGB", (128, 64)), "JPEG"),
            (SPRITE, Image.new("RGBA", (64, 128)), "PNG"),
            (SPRITE, Image.new("RGBA", (128, 64), "green"), "PNG"),
            (SPRITE, blank_cell, "PNG"),
            (SPRITE, repeated, "PNG"),
            (SPRITE, crossing, "PNG"),
            (SCENE, Image.new("RGBA", (640, 360)), "PNG"),
            (SCENE, Image.new("RGB", (640, 360), "navy"), "PNG"),
        ):
            with self.subTest(item=item, image=image), self.assertRaises(ValueError):
                generate_assets(server, self.project, [item], self.progress.append, provider="external")
            self.assertEqual(list(self.project.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
