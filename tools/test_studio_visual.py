"""Offline tests for review consent, visual diagnostics and keeping the better draft."""

import base64
import io
import json
from pathlib import Path
import unittest

from PIL import Image, PngImagePlugin

import studio_revision as rev
from studio_checks import _visual_checks
import test_studio_resume as fixture


GOOD = dict(visual=92, brief_match=83, issues=[], unverified=["Animation timing"])
LOW = dict(visual=45, brief_match=70, issues=["The timer overlaps the title"], unverified=[])


class VisualReviewTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.f.request.update(visual_review=True)
        self.missing = False
        self.sheet = False
        self.same_frame = False

        def tool(name, args):
            result = self.f.tool(name, args)
            if name == "genesis_playtest_capture":
                with Image.open(args["path"]) as capture:
                    image = capture.copy()
                revised = "recheck" in Path(args["path"]).parts and not self.same_frame
                image.putpixel((110 if revised else 100, 90), (255, 255, 255))
                meta = PngImagePlugin.PngInfo()
                meta.add_text("Comment", "not for review")
                image.save(args["path"], pnginfo=meta)
            if name == "genesis_playtest_inspect":
                result.update(font_ready=True, missing_glyphs=int(self.missing))
                if self.sheet and len(self.f.played) <= 2:
                    result["ui_widgets"][0]["sheet_fallback"] = True
                self.missing = False
            return result

        self.f.server.call_tool.side_effect = tool

    def run_game(self, *answers, **kwargs):
        result = self.f.worker(fixture.PLAN, fixture.edit("0", "1", actions=fixture.ACTIONS), *answers, **kwargs)
        self.assertEqual(result["kind"], "ready", result)
        self.assertFalse(self.f.root.exists())
        return result

    def test_missing_font_and_sheet_diagnostic(self):
        with self.assertRaisesRegex(ValueError, "no font loaded"):
            _visual_checks(dict(font_ready=False, ui_widgets=[dict(kind="button", label="暂停")]))
        result = _visual_checks(dict(font_ready=True, missing_glyphs=0, ui_widgets=[
            dict(kind="image", label="private", sheet_fallback=True)]),
            dict(ui_widgets=[dict(contrast_fallback=True)]))
        self.assertTrue(result["sheet_fallback"] and result["contrast_fallback"])
        self.assertNotIn("private", str(result))

    def test_missing_glyph_repair_is_text_only(self):
        self.missing = True
        result = self.run_game(fixture.edit("1", "2"), visual_review=False)
        self.assertIn("missing glyphs", json.loads(self.f.models[-1]["user"])["diagnostic"])
        self.assertTrue(all("image_png" not in m for m in self.f.models))
        self.assertIn("Not assessed", result["quality"])
        self.assertEqual(json.loads(result["test"])["visual_checks"]["package_frame_delta"], 0)

    def test_verify_never_reviews_even_with_flags(self):
        fixture.init_project(self.f.root)
        result = self.f.worker(new=False, op="verify", image_provider="external")
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn("Not assessed", result["quality"])
        self.assertFalse(self.f.models)
        self.assertNotIn("genesis_generate_image", self.f.tools)

    def test_sheet_fallback_triggers_text_repair_without_uploading(self):
        self.sheet = True
        self.f.image_widgets = [dict(kind="image", label="textures/hero.png", x=0, y=0, w=64, h=64)]
        plan = dict(fixture.PLAN, assets=[dict(kind="sprite", path="textures/hero.png", frames=8)])
        result = self.f.worker(plan, fixture.edit("0", "1", actions=fixture.ACTIONS),
                               fixture.edit("1", "2"), visual_review=False)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(self.f.models), 3)
        self.assertIn("spriteFrame", json.loads(self.f.models[-1]["user"])["diagnostic"])
        self.assertTrue(all("image_png" not in m for m in self.f.models))
        self.assertFalse(json.loads(result["test"])["visual_checks"]["sheet_fallback"])

    def test_review_and_repair_only_once(self):
        result = self.run_game(LOW, fixture.edit("1", "2"), GOOD)
        self.assertEqual([m["stage"] for m in self.f.models],
                         ["Game design", "Gameplay generation", "Visual review", "Gameplay repair", "Visual review"])
        self.assertIn("timer overlaps", json.loads(self.f.models[3]["user"])["diagnostic"])
        for m in self.f.models:
            self.assertEqual("image_png" in m, m["stage"] == "Visual review")
            if "image_png" in m:
                self.assertEqual(set(json.loads(m["user"])), {"request", "design"})
                with Image.open(io.BytesIO(base64.b64decode(m["image_png"], validate=True))) as image:
                    self.assertFalse(image.info)
        self.assertEqual(self.f.played, [fixture.ACTIONS] * 4)
        self.assertIn("Animation timing", result["quality"])
        self.assertEqual(json.loads(result["test"])["visual_review"], GOOD)
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        self.assertIn("score = 2", (self.f.root / rev.MAIN).read_text())

    def test_failed_revision_keeps_valid_project(self):
        result = self.run_game(LOW, fixture.edit("1", "broken"))
        self.assertIn("Kept the first", result["quality"])
        self.assertIn("score = 1", (self.f.work / "project" / rev.MAIN).read_text())
        self.assertEqual(len(self.f.models), 4)

    def test_identical_frame_skips_second_review(self):
        self.same_frame = True
        result = self.run_game(LOW, fixture.edit("1", "2"))
        self.assertEqual(json.loads(result["test"])["visual_review"], LOW)
        self.assertEqual(len(self.f.models), 4)
        self.assertIn("score = 1", (self.f.work / "project" / rev.MAIN).read_text())

    def test_lower_score_does_not_replace_previous_version(self):
        result = self.run_game(LOW, fixture.edit("1", "2"), dict(LOW, visual=99, brief_match=45))
        self.assertEqual(json.loads(result["test"])["visual_review"], LOW)
        self.assertIn("score = 1", (self.f.work / "project" / rev.MAIN).read_text())
        self.assertEqual(len(self.f.models), 5)

    def test_review_timeout_does_not_lose_draft(self):
        result = self.run_game(fixture.DISCONNECT)
        self.assertIn("Review unavailable", result["quality"])
        self.assertEqual(len(self.f.models), 3)
        self.assertFalse((self.f.work / "resume.json").exists())

    def test_invalid_score_cannot_trigger_repair(self):
        result = self.run_game(dict(LOW, visual=True))
        self.assertIsNone(json.loads(result["test"])["visual_review"])
        self.assertEqual(len(self.f.models), 3)


if __name__ == "__main__":
    unittest.main()
