"""Incremental generation, independent replays and persistent Studio file history."""

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import studio_agent as agent
import studio_revision as rev
import test_studio_resume as fixture


class RevisionTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "game"
        fixture.init_project(self.root)
        self.pointer = self.root / rev.UNDO

    def apply(self, n):
        work = self.root.parent / f"draft{n}"
        project = work / "project"
        base = rev.checkout(self.root, project)
        for name in (rev.MAIN, *rev.OUTPUTS, f"textures/{n}.png"):
            path = project / name
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_text(str(n))
        rev.review(self.root, work, base, False, "change")
        rev.apply(self.root, work)

    def assert_version(self, n):
        for name in (rev.MAIN, *rev.OUTPUTS, f"textures/{n}.png"):
            self.assertEqual((self.root / name).read_text(), str(n))

    def test_undo_redo_and_branch(self):
        for n in (1, 2, 3):
            self.apply(n)
        for n in (2, 1):
            rev.undo(self.root)
            self.assert_version(n)
            self.assertFalse((self.root / f"textures/{n + 1}.png").exists())
        rev.undo(self.root, redo=True)
        self.assert_version(2)
        self.apply(4)
        self.assert_version(4)
        with self.assertRaisesRegex(ValueError, "No Studio update"):
            rev.undo(self.root, redo=True)
        rev.undo(self.root)
        self.assert_version(2)

    def test_legacy_backup_migrates_only_on_write(self):
        self.apply(1)
        ref = rev.history(self.root)["undo"][0]
        index = self.root / ".studio" / ref[0] / "index.json"
        raw = index.read_bytes()
        self.pointer.write_bytes(raw)
        self.assertEqual(rev.history(self.root)["undo"], [ref])
        self.assertEqual(raw, self.pointer.read_bytes())
        self.apply(2)
        rev.undo(self.root)
        rev.undo(self.root)
        self.assertEqual((self.root / rev.MAIN).read_text(), "score = 0\n")
        self.assertFalse((self.root / rev.CHAT).exists())
        for n in (1, 2):
            rev.undo(self.root, redo=True)
            self.assert_version(n)

    def test_limit_prunes_only_owned_files(self):
        self.apply(1)
        first = self.root / ".studio" / rev.history(self.root)["undo"][0][0]
        extra = first / "extra"
        extra.write_text("not managed")
        for n in range(2, rev.HISTORY_LIMIT + 2):
            self.apply(n)
        self.assertFalse((first / "index.json").exists())
        self.assertEqual(extra.read_text(), "not managed")
        for _ in range(rev.HISTORY_LIMIT):
            rev.undo(self.root)
        self.assert_version(1)
        with self.assertRaisesRegex(ValueError, "No Studio update"):
            rev.undo(self.root)

    def test_redo_conflict_and_commit_failure_leave_state_intact(self):
        self.apply(1)
        self.apply(2)
        rev.undo(self.root)
        (self.root / rev.CHAT).write_text("user edit")
        before = rev.snapshot(self.root)
        with self.assertRaisesRegex(ValueError, "outside Studio"):
            rev.undo(self.root, redo=True)
        self.assertEqual(rev.snapshot(self.root), before)
        (self.root / rev.CHAT).write_text("1")
        before = rev.snapshot(self.root)
        replace = rev.os.replace

        def fail_pointer(src, dest):
            if dest == self.pointer:
                raise OSError("disk full")
            return replace(src, dest)

        with patch.object(rev.os, "replace", side_effect=fail_pointer), self.assertRaises(OSError):
            rev.undo(self.root, redo=True)
        self.assertEqual(rev.snapshot(self.root), before)
        rev.undo(self.root, redo=True)
        self.assert_version(2)

    def test_corrupted_index_is_not_applied(self):
        self.apply(1)
        index = self.root / ".studio" / rev.history(self.root)["undo"][0][0] / "index.json"
        index.write_bytes(index.read_bytes() + b" ")
        before = rev.snapshot(self.root)
        with self.assertRaisesRegex(ValueError, "index changed"):
            rev.undo(self.root)
        self.assertEqual(rev.snapshot(self.root), before)


class TurnTests(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        fixture.init_project(self.f.root)
        self.f.request.update(new=False)
        self.keys = []

    def turn(self, key, keep=True):
        f = self.f
        f.work = f.work.with_name("draft-" + key)
        f.work.mkdir()
        f.request.update(work=str(f.work), prompt="press " + key)
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[])
        review = f.worker(plan, review_design=True, keep_checks=keep)
        self.assertIn("design_review", review, review)
        if self.keys and not keep:
            self.assertIn("RESET", review["design_review"])
        n = len(self.keys)
        action = [dict(type="press", key=key, frames=2)]
        f.played.clear()
        f.tools.clear()
        result = f.worker(fixture.edit(str(n), str(n + 1), actions=action), resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(f.tools.count("genesis_pack_gpkg"), 1)
        self.assertEqual(f.tools.count("genesis_bench_evaluate"), 1)
        self.assertEqual(f.worker(op="apply")["kind"], "ready")
        self.keys.append(key)
        return json.loads(result["test"])

    def test_history_window_offline_replay_and_reset(self):
        for i, key in enumerate("abcde"):
            result = self.turn(key)
            self.assertEqual(len(result.get("previous", [])), min(i, agent.MAX_PREVIOUS))
        self.assertEqual([a[0]["key"] for a in self.f.played], list("eeddccbb"))
        f = self.f
        verify = f.work.with_name("verify")
        verify.mkdir()
        f.played.clear()
        result = f.worker(op="verify", work=str(verify))
        self.assertEqual(result["kind"], "ready", result)
        self.assertFalse(f.models)
        self.assertEqual([a[0]["key"] for a in f.played], list("eeddccbb"))
        self.assertNotIn("previous", self.turn("f", keep=False))
        self.assertEqual(len(self.turn("g")["previous"]), 1)
        self.assertEqual([a[0]["key"] for a in f.played], list("ggff"))

    def test_earlier_package_failure_blocks_publication(self):
        self.turn("a")
        self.turn("b")
        f = self.f
        f.played.clear()
        before = rev.snapshot(f.root)

        def drift(name, args):
            if name == "genesis_playtest_inspect" and len(f.played) == 4:
                return dict(ok=True, snapshot={"score": 2})
            return f.tool(name, args)

        f.server.call_tool.side_effect = drift
        verify = f.work.with_name("verify")
        verify.mkdir()
        failed = f.worker(op="verify", work=str(verify))
        self.assertIn("Previous turn -1: Package replay", failed["text"])
        self.assertFalse((verify / "review.json").exists())
        self.assertEqual(rev.snapshot(f.root), before)

    def test_removing_prior_audio_triggers_repair_not_regeneration(self):
        f = self.f
        f.worker(dict(fixture.PLAN, brief=fixture.BRIEF), review_design=True)
        sound = '\naudio:playFile("audio/star.wav", -8)'
        first = fixture.edit("0", "1" + sound, actions=fixture.ACTIONS)
        self.assertEqual(f.worker(first, resume=True, accept_design=True)["kind"], "ready")
        self.assertEqual(f.worker(op="apply")["kind"], "ready")
        work = f.work.with_name("followup")
        work.mkdir()
        f.request.update(prompt="new score", work=str(work))
        plan = dict(fixture.PLAN, brief=fixture.BRIEF, assets=[])
        review = f.worker(plan, review_design=True)
        self.assertIn("audio/star.wav", review["design_review"])
        bad = fixture.edit("1" + sound, "2", actions=fixture.ACTIONS)
        repair = fixture.edit("2", "2" + sound)
        result = f.worker(bad, repair, resume=True, accept_design=True)
        self.assertIn("Previous turn -1: Unused generated sfx", json.loads(f.models[-1]["user"])["diagnostic"])
        self.assertEqual(f.tools.count("genesis_generate_audio"), 1)
        self.assertIn("audio/star.wav", result["assembly"])
        self.assertIn("Previous turn -1: 收集星星", result["criteria"])
        self.assertIn("R2 [manual]", result["criteria"])

    def test_impossible_saved_chain_rejected(self):
        for count in (True, -1, 2, "1"):
            with self.assertRaises(ValueError):
                agent.saved_count([{}, {"previous_count": count}])
        with self.assertRaises(ValueError):
            agent.saved_count([{}, {"replan": True, "previous_count": 1}])
