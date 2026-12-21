"""Reviewed asset evidence: generation, game binding, package content and offline replay."""

import contextlib
import io
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch

import genesis_pack
import studio_agent as agent
import studio_assembly as assembly
import studio_revision as rev
import test_studio_resume as fixture


class AssemblyTests(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)

    def plan(self, *items):
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=list(items))
        review = self.f.worker(plan, review_design=True)
        self.assertIn("Asset assembly", review["design_review"])

    def verify(self):
        self.f.work = self.f.work.parent / "verify"
        self.f.work.mkdir()
        return self.f.worker(op="verify", new=False, work=str(self.f.work))

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "requires the real Player")
    @patch.object(agent, "report")
    def test_generated_local_sheet_and_target_in_both_captures(self, report):
        from genesis_mcp_server import GenesisMcpServer

        server = GenesisMcpServer()
        self.addCleanup(server.shutdown)
        request = dict(self.f.request, backend=os.environ["GENESIS_STUDIO_GPU"], benchmark=False,
                       visual_review=True, assembly_review=True)
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[
            dict(kind="sprite", path="ship.png", frames=4, role="actor", prompt="blue spaceship"),
            dict(kind="sprite", path="star.png", role="target", prompt="gold star")])
        edit = dict(summary="Collect stars", edits=[
            dict(path=rev.MAIN, old="canvas:drawRect(state.px - 12, state.py - 12, 24, 24, palette.accent)",
                 new='game_ui:spriteFrame("textures/ship.png",state.px-32,state.py-32,64,64,4,2)'),
            dict(path=rev.MAIN, old="canvas:drawRect(state.tx - target_half, state.ty - target_half, "
                                    "target_half * 2, target_half * 2, palette.reward)",
                 new='game_ui:image("textures/star.png",state.tx-32,state.ty-32,64,64)')])
        verdict = dict(visual=87, brief_match=91, unverified=[], subjects={
            key: dict(first="ok", second="ok", evidence="Visible") for key in ("scene", "A1", "A2")})
        with patch.object(agent, "ask", side_effect=[plan, edit, verdict]) as ask:
            agent.prepare(dict(request, review_design=True), self.f.root, self.f.work, server)
            result = agent.prepare(dict(request, resume=True, accept_design=True), self.f.root, self.f.work, server)
        self.assertEqual(ask.call_args.kwargs["stage"], "Assembly review")
        self.assertEqual(ask.call_args.args[1]["subjects"]["A1"]["frames"], 4)
        self.assertIn("textures/star.png [ok / ok]", result["quality"])
        self.assertEqual(result["assembly"].count("PNG pixel match (2/2)"), 2)
        self.assertEqual(json.loads(result["test"])["snapshot_checks"], ["R1"])
        self.assertFalse(server.sessions)

    def test_unreachable_audio_repaired_and_offline_uses_current_files(self):
        self.plan(dict(kind="sfx", path="star.wav"))
        bad = fixture.edit("0", "1", actions=fixture.ACTIONS)
        bad["edits"][0]["new"] += """ -- audio:playFile("audio/star.wav")
--[=[ require('lib.unused') ]=]
local msg = "require('lib.unused')"
"""
        bad["edits"].append(dict(path="scripts/lib/unused.lua", content='return "audio/star.wav"'))
        repair = fixture.edit("1", "2\naudio:playFile('audio/star.wav', -8)")
        result = self.f.worker(bad, repair, resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn("Unused generated sfx", json.loads(self.f.models[-1]["user"])["diagnostic"])
        self.assertEqual(self.f.tools.count("genesis_generate_audio"), 1)
        self.assertIn("WAV and reference", result["assembly"])
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        (self.f.root / "audio/star.wav").write_bytes(b"invalid wav")
        result = self.verify()
        self.assertIn("WAV", result["text"])
        self.assertFalse(self.f.models)

    def test_changed_package_stops_then_rechecks_without_model_or_regeneration(self):
        self.plan(dict(kind="sfx", path="star.wav"))
        def changed(name, args):
            if name != "genesis_pack_gpkg":
                return self.f.tool(name, args)
            data = (Path(args["project"]) / "audio/star.wav").read_bytes()
            with contextlib.redirect_stdout(io.StringIO()):
                genesis_pack.write_package(Path(args["output"]), {}, [("audio/star.wav", data[::-1])])
            return {"ok": True}
        self.f.server.call_tool.side_effect = changed
        edit = fixture.edit("0", '1\naudio:playFile("audio/star.wav", -8)', actions=fixture.ACTIONS)
        failed = self.f.worker(edit, resume=True, accept_design=True)
        self.assertTrue(failed["resumable"], failed)
        self.assertIn("differs from project", failed["text"])
        self.assertFalse((self.f.work / "review.json").exists())
        self.assertEqual(len(self.f.models), 1)
        self.f.server.call_tool.side_effect = self.f.tool
        result = self.f.worker(resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertFalse(self.f.models)
        self.assertEqual(self.f.tools.count("genesis_generate_audio"), 1)

    def test_package_missing_duplicate_corrupt_and_uncompressed(self):
        package = self.f.work / "sample.gpkg"
        path = "textures/star.png"
        file = self.f.work / path
        file.parent.mkdir()
        file.write_bytes(bytes(range(64)))
        pair = (path, file.read_bytes())
        entries = [dict(path=path)]
        for items in ([], [pair, pair], [pair]):
            with contextlib.redirect_stdout(io.StringIO()):
                genesis_pack.write_package(package, {}, items)
            if len(items) == 1:
                self.assertEqual(assembly.check_package(self.f.work, package, entries), {path: rev.digest(file)})
                package.write_bytes(package.read_bytes()[:-1])
            with self.assertRaises(assembly.VerificationError):
                assembly.check_package(self.f.work, package, entries)

    def test_new_target_on_existing_game_needs_pixels_and_matches_offline(self):
        fixture.init_project(self.f.root)
        self.f.request["new"] = False
        self.plan(dict(kind="sprite", path="star.png", frames=2, role="target", prompt="Gold star"))
        unused = fixture.edit("0", '1\nlocal asset = "textures/star.png"', actions=fixture.ACTIONS)
        missing = self.f.worker(unused, fixture.DISCONNECT, resume=True, accept_design=True)
        self.assertTrue(missing["resumable"], missing)
        self.assertIn("No generated sprite", json.loads(self.f.models[-1]["user"])["diagnostic"])
        self.f.image_widgets = [dict(kind="image", label="textures/star.png", x=30, y=30, w=64, h=64)]
        fixed = fixture.edit("1", '2\ngame_ui:spriteFrame("textures/star.png",30,30,64,64,2,0)')
        result = self.f.worker(fixed, resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn("PNG pixel match (2/2)", result["assembly"])
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        item, = json.loads((self.f.root / rev.CHAT).read_text())[-1]["assembly"]
        self.assertNotIn("prompt", item)
        self.assertEqual(item["provider"], "local")
        self.assertEqual(self.verify()["assembly"], result["assembly"])
        self.assertEqual(self.f.tools.count("genesis_generate_image"), 1)

    def test_invalid_history_and_concept_misuse_stop_locally(self):
        for entries in (None, [], [dict(kind="sprite", path="../bad.png", provider="local")],
                        [dict(kind="model", path="models/a.glb", image=[], provider="external")]):
            with self.assertRaises(ValueError):
                assembly.restore(self.f.work, entries)
        concept = dict(kind="concept", path="textures/guide.png")
        model = dict(kind="model", path="models/hero.glb", image=concept["path"])
        self.assertNotIn("prompt", assembly.plan([], [dict(model, prompt="private")])[0])
        with self.assertRaisesRegex(ValueError, "concept image link"):
            assembly.check_bindings(self.f.work, [model], [], set())
        with self.assertRaisesRegex(ValueError, "3D concept only"):
            with patch.object(assembly.studio_models, "check_scene"):
                assembly.check_bindings(self.f.work, [concept, model], [dict(model, geometry={"valid": True})],
                                        {concept["path"]})


if __name__ == "__main__":
    unittest.main()
