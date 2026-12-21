"""Offline P4-1 VFX asset validation, Studio edit rules and MCP schema coverage."""

import json
from pathlib import Path
import tempfile
import unittest

import genesis_cli
import studio_agent as agent
import studio_component_schema
import studio_revision as rev
import test_studio_resume as fixture


ROOT = Path(__file__).resolve().parents[1]


class StudioVfxTest(unittest.TestCase):
    def test_builtin_vfx_studio_scene_validates_cleanly(self):
        report = genesis_cli.validate_project(ROOT / "assets/scenes/vfx_studio.scene.json")
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["errors"], [])

    def test_cli_detects_missing_vfx_and_trail_textures(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            (proj / rev.MANIFEST).write_text(rev.dump(dict(name="VfxTest", entry_scene=rev.SCENE)))
            (proj / "vfx").mkdir()
            (proj / "vfx/good.vfx.json").write_text(rev.dump(dict(
                vfx_version=1, name="Good",
                layers=[dict(name="Root", particle_emitter=dict(version=1, texture="builtin:spark"))],
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="E1", components=dict(
                    particle_emitter=dict(version=1, texture="builtin:soft", vfx_asset="vfx/good.vfx.json"),
                    trail_renderer=dict(version=1, texture="builtin:ring"),
                ))
            ])))
            self.assertEqual(genesis_cli.validate_project(proj)["errors"], [])

            # Missing texture inside vfx/*.vfx.json and trail_renderer must fail validation.
            (proj / "vfx/bad.vfx.json").write_text(rev.dump(dict(
                vfx_version=1, name="Bad",
                layers=[dict(name="Root", particle_emitter=dict(version=1, texture="textures/missing_vfx.png"))],
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(entities=[
                dict(name="E1", components=dict(
                    trail_renderer=dict(version=1, texture="textures/missing_trail.png"),
                ))
            ])))
            errs = " ".join(genesis_cli.validate_project(proj)["errors"])
            self.assertIn("missing_vfx.png", errs)
            self.assertIn("missing_trail.png", errs)

    def test_studio_agent_validates_vfx_edits(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            valid_vfx = rev.dump(dict(
                vfx_version=1, name="Blast",
                layers=[dict(name="Core", particle_emitter=dict(version=1, texture="builtin:spark"))],
            ))
            agent.update_files(proj, dict(edits=[dict(path="vfx/blast.vfx.json", content=valid_vfx)]))
            self.assertTrue((proj / "vfx/blast.vfx.json").is_file())

            for bad in (
                rev.dump(dict(vfx_version=2, layers=[dict(name="A")])),
                rev.dump(dict(vfx_version=1, layers=[dict(name="A", script=dict(path="scripts/main.lua"))])),
                rev.dump(dict(vfx_version=1, layers=[dict(name="A", particle_emitter=dict(texture="../escape.png"))])),
            ):
                with self.assertRaises(ValueError):
                    agent.update_files(proj, dict(edits=[dict(path="vfx/bad.vfx.json", content=bad)]))

    def test_scene_schema_exposes_trail_and_vfx_lua(self):
        full = studio_component_schema.reference(compact=False)
        compact = studio_component_schema.reference(compact=True)
        self.assertIn("trail_renderer", compact["components"])
        self.assertIn("sub_emitters", full["components"]["particle_emitter"])
        self.assertIn("genesis.spawn_vfx", full["vfx_lua"])
        self.assertIn("genesis.vfx_burst", full["vfx_lua"])
        self.assertEqual(full["lua_types"]["trail_renderer"], "TrailRenderer")


if __name__ == "__main__":
    unittest.main()
