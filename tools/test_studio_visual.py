"""Offline tests for review consent, visual diagnostics and keeping the better draft."""

import base64
import io
import json
import os
from pathlib import Path
import unittest
from unittest.mock import Mock

from PIL import Image, PngImagePlugin

import studio_revision as rev
import studio_visual as visual
from studio_checks import ReviewSamples, _Frame, _visual_checks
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


def observation(first="ok", second=None):
    return dict(first=first, second=second or first, evidence="Target at the top left")


def verdict(first="ok", second=None):
    return dict(visual=88, brief_match=90, unverified=["Audio"],
                subjects=dict(scene=observation(), A1=observation(first, second)))


class AssemblyReviewTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.f.request.update(visual_review=True, assembly_review=True)
        self.f.image_widgets = [dict(kind="image", label="textures/star.png", x=30, y=30, w=64, h=64)]
        self.changed_state = False
        self.unchanged = False

        def tool(name, args):
            result = self.f.tool(name, args)
            if name == "genesis_playtest_capture":
                path = Path(args["path"])
                with Image.open(path) as src:
                    image = src.copy()
                revised = "recheck" in path.parts and not self.unchanged
                color = "red" if revised else "green" if "follow" in path.name else "blue"
                image.paste(color, (200, 20, 320, 60))
                meta = PngImagePlugin.PngInfo()
                meta.add_text("Comment", str(len(self.f.played)))
                image.save(path, pnginfo=meta)
            elif name == "genesis_playtest_inspect":
                # Not in the public score summary. A changed private field still invalidates a visual edit.
                result["snapshot"]["internal"] = ["not for model", self.changed_state and len(self.f.played) > 2]
            return result

        self.f.server.call_tool.side_effect = tool
        self.plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[
            dict(kind="sprite", path="star.png", role="target", frames=4)])
        self.edit = fixture.edit("0", '1\ngame_ui:spriteFrame("textures/star.png",30,30,64,64,4,0)',
                                 actions=fixture.ACTIONS)
        self.fix = dict(summary="Move sprite", edits=[dict(path=rev.MAIN, old="30,30", new="40,40")])

    def generate(self, *answers):
        result = self.f.worker(self.plan, review_design=True)
        self.assertIn("Assembly review", result["design_review"])
        self.assertFalse(any("image_png" in m for m in self.f.models))
        result = self.f.worker(self.edit, *answers, resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.f.tools.count("genesis_generate_image"), 1)
        self.assertNotIn("not for model", result["test"])
        return result

    def test_verified_sheet_and_repair_even_with_high_score(self):
        result = self.generate(verdict("scale"), self.fix, verdict())
        self.assertEqual([m["stage"] for m in self.f.models],
                         ["Gameplay generation", "Assembly review", "Gameplay repair", "Assembly review"])
        review, repair = self.f.models[1:3]
        context = json.loads(review["user"])
        self.assertEqual(set(context), {"request", "design", "subjects"})
        self.assertEqual(context["subjects"]["A1"], dict(kind="sprite", role="target", frames=4, tile="A1"))
        self.assertNotIn("star.png", review["user"])
        self.assertNotIn("image_png", repair)
        self.assertIn("textures/star.png", json.loads(repair["user"])["diagnostic"])
        with Image.open(io.BytesIO(base64.b64decode(review["image_png"], validate=True))) as sheet:
            self.assertEqual(sheet.size, (820, 720))
            self.assertFalse(sheet.info)
            self.assertEqual(sheet.getpixel((210, 25)), (0, 0, 255))
            self.assertEqual(sheet.getpixel((210, 385)), (0, 128, 0))
            self.assertEqual(sheet.getpixel((698, 66)), (255, 255, 255))
        self.assertEqual(self.f.played, [fixture.ACTIONS] * 4)
        self.assertIn("scale (Target at the top left) -> ok / ok", result["quality"])
        self.assertEqual((self.f.work / "before.png").read_bytes(), base64.b64decode(review["image_png"]))
        self.assertEqual((self.f.work / "comparison.png").read_bytes(), base64.b64decode(self.f.models[-1]["image_png"]))
        self.assertNotIn("comparison.png", result["files"])
        self.assertIn("40,40", (self.f.work / "project" / rev.MAIN).read_text())
        self.assertFalse(self.f.root.exists())

    def test_one_frame_not_a_confirmed_defect(self):
        result = self.generate(verdict("occluded", "uncertain"))
        self.assertIn("occluded / uncertain", result["quality"])
        self.assertEqual(len(self.f.models), 2)

    def test_changed_private_state_cannot_be_adopted(self):
        self.changed_state = True
        result = self.generate(verdict("layout"), self.fix)
        self.assertIn("Kept the first", result["quality"])
        self.assertEqual(len(self.f.models), 3)
        self.assertNotIn("40,40", (self.f.work / "project" / rev.MAIN).read_text())

    def test_metadata_only_change_skips_second_review(self):
        self.unchanged = True
        result = self.generate(verdict("layout"), self.fix)
        self.assertIn("Kept the first", result["quality"])
        self.assertEqual(len(self.f.models), 3)

    def test_higher_scores_with_new_issue_still_rejected(self):
        better = dict(verdict(), visual=99, brief_match=99)
        better["subjects"]["scene"] = observation("lighting")
        result = self.generate(verdict("occluded"), self.fix, better)
        self.assertIn("Kept the first", result["quality"])
        self.assertIn("occluded / occluded", result["quality"])
        self.assertFalse((self.f.work / "before.png").exists())
        self.assertEqual((self.f.work / "comparison.png").read_bytes(), base64.b64decode(self.f.models[1]["image_png"]))

    def test_invented_subject_cannot_trigger_repair(self):
        answer = verdict("facing")
        answer["subjects"]["extra"] = observation()
        result = self.generate(answer)
        self.assertIn("Review unavailable", result["quality"])
        self.assertEqual(len(self.f.models), 2)

    def test_consent_locked_at_design(self):
        self.assertEqual(self.f.worker(review_design=True, visual_review=False)["kind"], "error")
        self.assertFalse(self.f.models)
        self.f.worker(self.plan, review_design=True, assembly_review=False)
        self.assertEqual(self.f.worker(resume=True, accept_design=True)["kind"], "error")
        self.assertFalse(self.f.models)

    def test_no_upload_after_reference_changed_and_noise_is_bounded(self):
        image = Image.frombytes("RGB", (640, 360), os.urandom(640 * 360 * 3))
        frame = _Frame(image, {}, {}, set(), {})
        samples = ReviewSamples(frames=[frame, frame])
        _, _, png = visual._comparison(self.f.work, [], samples)
        self.assertLessEqual(len(png), 1_400_000)
        name = "textures/star.png"
        (self.f.work / "textures").mkdir()
        image.save(self.f.work / name)
        ask = Mock()
        task = dict(request="Play", design="Game", generated_assets=[name])
        self.assertIsNone(visual.assess(None, task, ask, Mock(), project=self.f.work,
                                      entries=[dict(kind="background", path=name)], samples=samples))
        ask.assert_not_called()


if __name__ == "__main__":
    unittest.main()
