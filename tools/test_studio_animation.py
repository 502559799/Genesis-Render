"""Offline P4-2 Animation graph validation, Studio edit rules and MCP schema coverage."""

from pathlib import Path
import tempfile
import unittest

import genesis_cli
import studio_agent as agent
import studio_component_schema
import studio_revision as rev
import test_studio_resume as fixture


ROOT = Path(__file__).resolve().parents[1]


class StudioAnimationTest(unittest.TestCase):
    def test_builtin_animation_studio_scene_validates_cleanly(self):
        report = genesis_cli.validate_project(ROOT / "assets/scenes/animation_studio.scene.json")
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["errors"], [])

    def test_cli_validates_and_rejects_bad_animgraph_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            (proj / rev.MANIFEST).write_text(rev.dump(dict(name="AnimTest", entry_scene=rev.SCENE)))
            (proj / "animations").mkdir()
            (proj / "animations/hero.animgraph.json").write_text(rev.dump(dict(
                version=1,
                kind="Genesis.AnimationTree",
                active=True,
                root=dict(type="state_machine", states=[dict(name="Idle", clip="Idle")], transitions=[]),
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="Hero", components=dict(
                    animation_tree=dict(enabled=True, active=True, graph="animations/hero.animgraph.json"),
                ))
            ])))
            self.assertEqual(genesis_cli.validate_project(proj)["errors"], [])

            # Invalid animation graph schema and missing graph file must both fail validation.
            (proj / "animations/bad.animgraph.json").write_text(rev.dump(dict(
                version=1,
                kind="Genesis.AnimationTree",
                root=dict(type="unknown_node"),
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="Hero", components=dict(
                    animation_tree=dict(graph="animations/missing.animgraph.json"),
                ))
            ])))
            errs = " ".join(genesis_cli.validate_project(proj)["errors"])
            self.assertIn("missing.animgraph.json", errs)
            self.assertIn("unknown_node", errs)

    def test_studio_agent_validates_animgraph_edits(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            valid_ag = rev.dump(dict(
                version=1,
                kind="Genesis.AnimationTree",
                active=True,
                root=dict(type="blend_space_2d", parameter_x="mx", parameter_y="my", points=[]),
            ))
            agent.update_files(proj, dict(edits=[dict(path="animations/hero.animgraph.json", content=valid_ag)]))
            self.assertTrue((proj / "animations/hero.animgraph.json").is_file())

            for bad in (
                rev.dump(dict(version=2, kind="Genesis.AnimationTree", root=dict(type="clip"))),
                rev.dump(dict(version=1, kind="Genesis.AnimationTree", root=dict(type="clip", script="x"))),
                rev.dump(dict(version=1, kind="Genesis.AnimationTree", root=dict(type="clip", clip="../bad"))),
            ):
                with self.assertRaises(ValueError):
                    agent.update_files(proj, dict(edits=[dict(path="animations/bad.animgraph.json", content=bad)]))

    def test_scene_schema_exposes_animation_tree_and_lua(self):
        full = studio_component_schema.reference(compact=False)
        compact = studio_component_schema.reference(compact=True)
        self.assertIn("animation_tree", compact["components"])
        self.assertIn("clip_events", full["components"]["animation_tree"])
        self.assertIn("genesis.anim_travel", full["anim_lua"])
        self.assertIn("genesis.anim_event", full["anim_lua"])
        self.assertEqual(full["lua_types"]["animation_tree"], "AnimationTree")


if __name__ == "__main__":
    unittest.main()
