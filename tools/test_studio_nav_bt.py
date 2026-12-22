"""Offline P4-3 Navigation & Behavior Tree validation, Studio edit rules and MCP schema coverage."""

from pathlib import Path
import tempfile
import unittest

import genesis_cli
import studio_agent as agent
import studio_component_schema
import studio_revision as rev
import test_studio_resume as fixture


ROOT = Path(__file__).resolve().parents[1]


class StudioNavBtTest(unittest.TestCase):
    def test_builtin_navigation_bt_studio_scene_validates_cleanly(self):
        report = genesis_cli.validate_project(ROOT / "assets/scenes/navigation_bt_studio.scene.json")
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["errors"], [])

    def test_cli_validates_and_rejects_bad_bt_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            (proj / rev.MANIFEST).write_text(rev.dump(dict(name="NavBtTest", entry_scene=rev.SCENE)))
            (proj / "ai").mkdir()
            (proj / "ai/guard.bt.json").write_text(rev.dump(dict(
                version=1,
                kind="Genesis.BehaviorTree",
                name="Guard",
                root=dict(type="sequence", name="Root", children=[dict(type="wait", duration=0.5)]),
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="Guard", components=dict(
                    nav_agent=dict(max_speed=3.0),
                    behavior_tree=dict(enabled=True, active=True, tree="ai/guard.bt.json"),
                ))
            ])))
            self.assertEqual(genesis_cli.validate_project(proj)["errors"], [])

            (proj / "ai/bad.bt.json").write_text(rev.dump(dict(
                version=1, kind="Genesis.BehaviorTree", root=dict(type="invalid_node"),
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="Guard", components=dict(
                    behavior_tree=dict(tree="ai/missing.bt.json"),
                ))
            ])))
            errs = " ".join(genesis_cli.validate_project(proj)["errors"])
            self.assertIn("missing.bt.json", errs)
            self.assertIn("invalid_node", errs)

    def test_studio_agent_validates_bt_edits(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            valid_bt = rev.dump(dict(
                version=1,
                kind="Genesis.BehaviorTree",
                name="Scout",
                root=dict(type="selector", name="Root", children=[]),
            ))
            agent.update_files(proj, dict(edits=[dict(path="ai/scout.bt.json", content=valid_bt)]))
            self.assertTrue((proj / "ai/scout.bt.json").is_file())

            for bad in (
                rev.dump(dict(version=2, kind="Genesis.BehaviorTree", root=dict(type="sequence"))),
                rev.dump(dict(version=1, kind="Genesis.BehaviorTree", root=dict(type="sequence", code="x"))),
                rev.dump(dict(version=1, kind="Genesis.BehaviorTree", root=dict(type="move_to", bb_key="../bad"))),
            ):
                with self.assertRaises(ValueError):
                    agent.update_files(proj, dict(edits=[dict(path="ai/bad.bt.json", content=bad)]))

    def test_scene_schema_exposes_nav_bt_and_lua(self):
        full = studio_component_schema.reference(compact=False)
        compact = studio_component_schema.reference(compact=True)
        for key in ("nav_mesh", "nav_obstacle", "nav_agent", "behavior_tree"):
            self.assertIn(key, compact["components"])
        self.assertIn("genesis.nav_find_path", full["nav_bt_lua"])
        self.assertIn("genesis.bt_status", full["nav_bt_lua"])
        self.assertEqual(full["lua_types"]["behavior_tree"], "BehaviorTree")
        self.assertEqual(full["lua_types"]["nav_agent"], "NavAgent")


if __name__ == "__main__":
    unittest.main()
