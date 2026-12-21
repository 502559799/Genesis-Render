"""Template discovery, local module reuse and immutable project boundaries."""

import json
import os
import unittest
from unittest.mock import patch

import game_catalog
import genesis_mcp_server as mcp
import studio_agent as agent
import studio_checks
import studio_revision as rev
import test_studio_resume as fixture


class CatalogTests(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "requires real Player")
    @patch.object(agent, "report")
    def test_agent_reuses_round_in_arcade(self, report):
        f = fixture.StudioResumeTest()
        f.setUp()
        self.addCleanup(f.doCleanups)
        server = mcp.GenesisMcpServer()
        self.addCleanup(server.shutdown)
        request = dict(f.request, backend=os.environ["GENESIS_STUDIO_GPU"], benchmark=False)
        plan = dict(fixture.PLAN, assets=[], brief=fixture.BRIEF, reuse_modules=["round"])
        answer = dict(summary="Award combo points for consecutive pickups", edits=[
            dict(path=rev.MAIN, old="local canvas = nil",
                 new='local canvas = nil\nlocal run = require("lib.round").new(10, 3, studio.points)'),
            dict(path=rev.MAIN, old="local function start_run()", new="local function start_run()\n    run:reset()"),
            dict(path=rev.MAIN, old="state.score = state.score + studio.points",
                 new="state.score = state.score + run:hit()")],
            actions=[dict(type="press", key="space", frames=2)] * 3)
        with patch.object(agent, "ask", side_effect=[plan, answer]):
            agent.prepare(dict(request, review_design=True), f.root, f.work, server)
            result = agent.prepare(dict(request, resume=True, accept_design=True), f.root, f.work, server)
        self.assertEqual(json.loads(result["test"])["after"]["score"], 30)
        self.assertIn("scripts/lib/round.lua", result["files"])
        self.assertFalse(f.root.exists())

    def test_shared_catalog(self):
        server = mcp.GenesisMcpServer()
        self.addCleanup(server.shutdown)
        catalog = server.call_tool("genesis_list_templates", {})
        init = next(t for t in mcp.TOOLS if t["name"] == "genesis_init_project")
        names = [entry["id"] for entry in catalog["templates"]]
        self.assertEqual(names, list(agent.TEMPLATES))
        self.assertEqual(names, init["inputSchema"]["properties"]["archetype"]["enum"])
        for entry in catalog["templates"]:
            self.assertEqual(studio_checks.playtest_actions([], entry["id"]), entry["actions"])
        for names in (["round", "round"], ["studio"], ["../bad"], "pads", [None]):
            self.assertFalse(server.call_tool("genesis_init_project", {"modules": names})["ok"])

    def test_custom_module_is_not_overwritten(self):
        f = fixture.StudioResumeTest()
        f.setUp()
        self.addCleanup(f.doCleanups)
        fixture.init_project(f.root)
        path = f.root / "scripts/lib/round.lua"
        path.write_text("return 'custom'")
        result = f.worker(dict(fixture.PLAN, reuse_modules=["round"]), new=False)
        self.assertIn("Custom lib.round", result["text"])
        self.assertEqual(path.read_text(), "return 'custom'")
        self.assertNotIn("genesis_generate_audio", f.tools)

    def test_add_verify_restore_and_recheck(self):
        f = fixture.StudioResumeTest()
        f.setUp()
        self.addCleanup(f.doCleanups)
        fixture.init_project(f.root)
        (f.root / rev.SCENE).write_text(json.dumps({"entities": [{"components": {
            "script": {"path": rev.MAIN, "language": "lua"}}}]}))
        f.request.update(new=False)
        plan = dict(fixture.PLAN, assets=[], brief=fixture.BRIEF, reuse_modules=["round"])
        review = f.worker(plan, review_design=True)
        self.assertIn("Reuse lib.round", review["design_review"])
        self.assertIn("2d_memory", json.loads(f.models[0]["user"])["template_catalog"])
        path = f.root / "scripts/lib/round.lua"
        self.assertFalse(path.exists())
        first = fixture.edit("0", "1 -- require('lib.round')", actions=fixture.ACTIONS)
        second = fixture.edit("1", "require('lib.round').new(3,2,10):hit()")
        result = f.worker(first, second, resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        repaired = json.loads(f.models[-1]["user"])
        self.assertIn("Missing reachable require", repaired["diagnostic"])
        self.assertIn("scripts/lib/round.lua", repaired["files"])
        self.assertFalse(path.exists())
        self.assertEqual(f.worker(op="apply")["kind"], "ready")
        self.assertEqual(path.read_bytes(), game_catalog.library("round").read_bytes())
        self.assertEqual(f.worker(op="undo")["kind"], "ready")
        self.assertFalse(path.exists())
        self.assertEqual(f.worker(op="redo")["kind"], "ready")
        self.assertTrue(path.is_file())
        (f.root / rev.MAIN).write_text("score = 0")
        work = f.work.with_name("verify")
        work.mkdir()
        result = f.worker(op="verify", work=str(work))
        self.assertIn("Missing reachable require", result["text"])
        self.assertFalse(f.models)
