"""Offline media contract and final-frame checks; no model or GPU required."""

import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

from PIL import Image

from genesis_cli import collect_scene_asset_refs, validate_media_fields, validate_gaussian_fields, resolve_asset
from studio_agent import api_reference, required_art
from studio_asset_jobs import asset_spec
from studio_checks import validate_assets
from studio_screen import check_screen, screen_textures


class ScreenTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        (root / "genesis.project.json").write_text(json.dumps({"entry_scene": "entry.scene.json"}))
        entities = [{"components": {"sprite": {"texture": n}}} for n in ("bg.png", "runner.png")]
        (root / "entry.scene.json").write_text(json.dumps(dict(entities=entities)))
        self.frame = Image.new("RGB", (96, 48), "#153d52")
        self.frame.save(root / "bg.png")
        strip = Image.new("RGBA", (32, 16), "red")
        strip.paste("yellow", (16, 0, 24, 16))
        strip.paste("cyan", (24, 0, 32, 16))
        strip.save(root / "runner.png")
        self.textures = screen_textures(root)
        self.bg = dict(asset="bg.png", status="submitted", rect=[0, 0, 96, 48], uv=[0, 0, 1, 1],
                       rotation=0, tint=[1, 1, 1, 1], id=1)
        self.actor = dict(self.bg, asset="runner.png", rect=[16, 12, 16, 16], uv=[1, 0, .5, 1], id=2)

    def check(self, *sprites):
        return check_screen(self.frame, dict(screen_sprites=list(sprites)), self.textures)

    def test_planned_sheet_rejects_whole_strip_wrong_grid_and_implicit_fallback(self):
        self.frame.paste("red", (16, 12, 32, 28))
        def sample(uv, fallback=False):
            actor = dict(self.actor, uv=uv, sheet_fallback=fallback)
            return check_screen(self.frame, dict(screen_sprites=[actor]), self.textures, sheets={"runner.png": 2})
        for uv in ([0, 0, 1, 1], [0, 0, .25, 1], [.1, 0, .6, 1], [0, 0, .5, .5]):
            with self.assertRaisesRegex(ValueError, "aligned cell"):
                sample(uv)
        with self.assertRaisesRegex(ValueError, "aligned cell"):
            sample([0, 0, .5, 1], True)
        for uv in ([0, 0, .5, 1], [63.5/128, .5/64, .5/128, 63.5/64]):
            self.assertEqual(sample(uv)["sprites_matched"], 1)

    def test_generation_gets_real_property_types(self):
        server = Mock()
        props = [dict(name="size", type="number"), dict(name="screen_position", type="vec3")]
        schema = dict(globals={}, types={"SpriteAnimation": dict(properties=props)})
        server.call_tool.return_value = dict(ok=True, schema=schema)
        self.assertEqual(api_reference(server)["types"]["SpriteAnimation"]["property_types"],
                         {"size": "number", "screen_position": "vec3"})

    def test_gaussian_scene_and_graph_references(self):
        comps = dict(gaussian_splat=dict(path="res://splats/a.spz"), gaussian=dict(path="unused.ply"))
        graph = dict(nodes=[dict(type="gaussian_splats", asset="splats/b.splat")])
        scene = dict(entities=[dict(components=comps)], render=dict(pipeline_graph=graph))
        errors = []
        validate_gaussian_fields(scene, "main", errors)
        self.assertEqual(errors, [])
        self.assertCountEqual(collect_scene_asset_refs(scene), [
            ("pipeline_graph.gaussian_splats.asset", "splats/b.splat"),
            ("components.gaussian_splat.path", "res://splats/a.spz")])
        self.assertEqual(resolve_asset(Path("/project"), "res://splats/a.spz"), Path("/project/splats/a.spz"))
        comps.clear()
        comps["gaussian"] = dict(source_path="legacy.ply", max_splats=-1)
        validate_gaussian_fields(scene, "main", errors)
        self.assertIn(("components.gaussian_splat.path", "legacy.ply"), collect_scene_asset_refs(scene))
        self.assertEqual(len(errors), 1)
        self.assertIn("max_splats", errors[0])
        for value in (-1, True, 1000001, "2", float("nan")):
            comps["gaussian"] = dict(source_path="legacy.ply", lod_distance=value)
            errors.clear()
            validate_gaussian_fields(scene, "main", errors)
            self.assertEqual(len(errors), 1)
            self.assertIn("lod_distance", errors[0])
        for value in (1.5, 2, 3.33, 1.49, 3.331, True, "2", float("nan"), float("inf")):
            comps["gaussian"] = dict(source_path="legacy.ply", large_splat_sigma=value)
            errors.clear()
            validate_gaussian_fields(scene, "main", errors)
            self.assertEqual(len(errors), 0 if value in (1.5, 2, 3.33) else 1)
            if errors:
                self.assertIn("large_splat_sigma", errors[0])

    def test_only_effective_media_aliases_are_checked(self):
        errors = []
        comps = dict(sprite=dict(size=24, width=[1, 2], screen_position=[0, 0]),
                     sprite_animation=dict(size=[0, 0]), mesh=dict(size=[3, 4]),
                     video_player=dict(path="film.mp4", width=128))
        scene = dict(entities=[dict(name="Example", components=comps)])
        validate_media_fields(scene, "main", errors)
        self.assertEqual(errors, [])
        self.assertIn(("components.video_player.path", "film.mp4"), collect_scene_asset_refs(scene))
        comps["sprite"]["size"] = [32, 16]
        comps["video_player"]["width"] = True
        validate_media_fields(scene, "main", errors)
        self.assertEqual(len(errors), 2)
        self.assertIn("(Example) components.sprite.size", errors[0])
        self.assertIn("video_player.width", errors[1])

    def test_hud_only_or_background_over_actor_cannot_pass(self):
        self.frame.paste("white", (0, 0, 60, 6))
        with self.assertRaisesRegex(ValueError, "foreground"):
            self.check(self.bg, self.actor)
        self.frame.paste("black", (0, 6, 96, 48))
        with self.assertRaisesRegex(ValueError, "full-screen"):
            self.check(self.bg, self.actor)

    def test_sliver_behind_hud_and_dark_outline_are_not_a_scene(self):
        self.frame.paste("black", (0, 7, 96, 48))
        with self.assertRaisesRegex(ValueError, "full-screen"):
            self.check(self.bg)
        sprite = Image.new("RGB", (16, 16), "black")
        sprite.paste("orange", (1, 1, 15, 15))
        sprite.save(self.textures["runner.png"])
        with self.assertRaisesRegex(ValueError, "foreground"):
            self.check(dict(self.actor, uv=[0, 0, 1, 1]))

    def test_planned_role_must_reach_gameplay(self):
        required = {"background": {"textures/bg.png"}, "sprite": {"textures/runner.png", "textures/sparks.png"}}
        sample = dict(screen_sprites=[self.bg], ui_widgets=[dict(kind="image", label="textures/runner.png",
                                                               x=-32, y=0, w=16, h=16)])
        with self.assertRaisesRegex(ValueError, "No generated sprite"):
            check_screen(self.frame, sample, self.textures, required)
        widget = sample["ui_widgets"][0]
        widget.update(x=0, uv=[0, 0, .5, 1], tint=[1, 1, 1, 1])
        with self.assertRaisesRegex(ValueError, "No generated sprite"):
            check_screen(self.frame, sample, self.textures, required)
        self.frame.paste("red", (0, 0, 16, 16))
        self.assertEqual(check_screen(self.frame, sample, self.textures, required)["sprites_matched"], 2)
        for change in (dict(x=-15), dict(uv=[.5, 0, 1, 1]), dict(tint=[1, 1, 1, 0]), dict(uv=None)):
            sample["ui_widgets"] = [dict(widget, **change)]
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "No generated sprite"):
                check_screen(self.frame, sample, self.textures, required)

    def test_scene_image_uses_texture_not_text_and_fits_before_clipping(self):
        item = dict(kind="image", entity_id=3, label="Hero", asset="runner.png",
                    image_rect=[0, 0, 32, 32], x=16, y=0, w=16, h=32, preserve_aspect=True,
                    uv=[0, 0, 1, 1], tint=[1, 1, 1, 1])
        required = {"sprite": {"textures/runner.png"}}
        sample = dict(screen_sprites=[], ui_widgets=[item])
        self.frame.paste("yellow", (16, 8, 24, 24))
        self.frame.paste("cyan", (24, 8, 32, 24))
        self.assertEqual(check_screen(self.frame, sample, self.textures, required)["sprites_matched"], 1)
        item.update(asset="", label="runner.png")
        with self.assertRaisesRegex(ValueError, "No generated sprite"):
            check_screen(self.frame, sample, self.textures, required)

    def test_ui_only_duplicate_instance_and_tint(self):
        item = dict(kind="image", label="textures/runner.png", x=16, y=12, w=16, h=16,
                    uv=[0, 0, .5, 1], tint=[.5, 1, 1, 1])
        sample = dict(screen_sprites=[], ui_widgets=[dict(item, x=50), item])
        required = {"sprite": {"textures/runner.png"}}
        self.frame.paste("#800000", (16, 12, 32, 28))
        self.assertEqual(check_screen(self.frame, sample, self.textures, required)["sprites_matched"], 1)
        sample["snapshot"] = dict(phase="paused")
        with self.assertRaisesRegex(ValueError, "active gameplay"):
            check_screen(self.frame, sample, self.textures, required)

    def test_roles_survive_generation_and_require_independent_subjects(self):
        root = self.textures["runner.png"].parent
        (root / "textures").mkdir()
        target = dict(kind="sprite", path="textures/goal.png", role="target")
        ((_, _, args),) = validate_assets(root, [target])
        self.assertNotIn("role", args)
        with self.assertRaisesRegex(ValueError, "role"):
            validate_assets(root, [dict(target, role="unknown")])
        Image.new("RGB", (64, 64), "lime").save(root / target["path"])
        specs = [asset_spec(root, target), dict(kind="sprite", path="runner.png"),
                 dict(kind="sprite", path="later.png", role="variant"),
                 dict(kind="sprite", path="spark.png", role="effect")]
        task = dict(new_project=True, target_archetype="2d_arcade", asset_specs=specs,
                    generated_assets=[s["path"] for s in specs])
        required = required_art(Mock(task=task, completed_assets=[]))
        self.assertEqual(len(required), 2)
        sample = dict(screen_sprites=[dict(self.actor, asset="goal.png", rect=[60, 0, 16, 16]),
                                      dict(self.actor, uv=[0, 0, .5, 1])])
        self.frame.paste("lime", (60, 0, 76, 16))
        with self.assertRaisesRegex(ValueError, "actor: runner"):
            check_screen(self.frame, sample, screen_textures(root), required)
        self.frame.paste("red", (16, 12, 32, 28))
        self.assertEqual(check_screen(self.frame, sample, screen_textures(root), required)["sprites_matched"], 2)

    def test_top_left_and_visibility(self):
        with self.assertRaisesRegex(ValueError, "top-left"):
            self.check(dict(self.bg, rect=[48, 24, 96, 48]))
        for status in ("invalid_size", "not_submitted", "offscreen", "transparent"):
            with self.subTest(status=status), self.assertRaises(ValueError):
                self.check(dict(self.actor, status=status))
        self.assertEqual(self.check(self.bg, dict(self.actor, status="offscreen"))["sprites_submitted"], 1)
        self.assertEqual(self.check(), {})  # no active screen-space entities
        self.assertEqual(check_screen(self.frame, {}, {}), {})  # pure UI or 3D
        with self.assertRaisesRegex(ValueError, "Rebuild"):
            check_screen(self.frame, {}, self.textures)

    def test_probes_selected_frame_flipped_and_clipped(self):
        self.frame.paste("cyan", (16, 12, 24, 28))
        self.frame.paste("yellow", (24, 12, 32, 28))
        self.frame.paste("white", (2, 0, 60, 6))
        self.assertEqual(self.check(self.bg, self.actor)["sprites_matched"], 2)
        with self.assertRaisesRegex(ValueError, "foreground"):
            self.check(self.bg, dict(self.actor, uv=[0, 0, .5, 1]))
        self.frame.paste("yellow", (0, 12, 8, 28))
        self.assertEqual(self.check(dict(self.actor, rect=[-8, 12, 16, 16]))["sprites_matched"], 1)
        self.frame.paste("cyan", (16, 12, 32, 20))
        self.frame.paste("yellow", (16, 20, 32, 28))
        self.assertEqual(self.check(dict(self.actor, rotation=90))["sprites_matched"], 1)
        with self.assertRaisesRegex(ValueError, "foreground"):
            self.check(dict(self.actor, rotation=-90))

    def test_intentional_dark_scene_and_pause_overlay(self):
        self.frame.paste("#030402", (0, 0, 96, 48))
        self.frame.save(self.textures["bg.png"])
        self.frame.putpixel((3, 2), (254, 0, 0))
        self.assertEqual(self.check(self.bg)["sprites_matched"], 1)
        result = check_screen(self.frame, dict(snapshot={"phase": "paused"}, screen_sprites=[self.actor]),
                              self.textures)
        self.assertEqual(result["sprites_matched"], 0)
