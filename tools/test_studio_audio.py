"""Offline P4-4 Audio Mixing & Spatial Audio validation, Studio edit rules and MCP schema coverage."""

from pathlib import Path
import tempfile
import unittest

import genesis_cli
import studio_agent as agent
import studio_component_schema
import studio_revision as rev
import test_studio_resume as fixture


ROOT = Path(__file__).resolve().parents[1]


class StudioAudioTest(unittest.TestCase):
    def test_builtin_audio_spatial_studio_scene_validates_cleanly(self):
        report = genesis_cli.validate_project(ROOT / "assets/scenes/audio_spatial_studio.scene.json")
        self.assertTrue(report["ok"], report)
        self.assertEqual(report["errors"], [])

    def test_cli_validates_and_rejects_bad_bus_layout_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            (proj / rev.MANIFEST).write_text(rev.dump(dict(name="AudioMixTest", entry_scene=rev.SCENE)))
            (proj / "audio").mkdir(exist_ok=True)
            (proj / "audio/mix.bus.json").write_text(rev.dump(dict(
                version=1,
                buses=[
                    dict(name="Master", send="", volume_db=0.0, effects=[]),
                    dict(name="Music", send="Master", volume_db=-2.0,
                         ducking=dict(source_bus="SFX", threshold_db=-24.0, amount_db=-10.0), effects=[]),
                    dict(name="SFX", send="Master", volume_db=0.0, effects=[]),
                ],
                snapshots=[dict(name="Default", buses=[dict(name="Master", volume_db=0.0)])],
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(
                audio=dict(bus_layout="audio/mix.bus.json", active_snapshot="Default"),
                entities=[
                    dict(name="Zone", components=dict(
                        audio_reverb_zone=dict(shape="box", reverb_bus="Master", half_extents=[3, 2, 3]),
                    ))
                ],
            )))
            self.assertEqual(genesis_cli.validate_project(proj)["errors"], [])

            (proj / "audio/bad.bus.json").write_text(rev.dump(dict(
                version=1, buses=[dict(name="SFX", send="Master")],
            )))
            (proj / rev.SCENE).write_text(rev.dump(dict(
                audio=dict(bus_layout="audio/missing.bus.json"),
                entities=[],
            )))
            errs = " ".join(genesis_cli.validate_project(proj)["errors"])
            self.assertIn("missing.bus.json", errs)
            self.assertIn("Master", errs)

    def test_studio_agent_validates_bus_layout_edits(self):
        with tempfile.TemporaryDirectory() as tmp:
            proj = Path(tmp)
            fixture.init_project(proj)
            valid_bus = rev.dump(dict(
                version=1,
                buses=[dict(name="Master", send="", volume_db=0.0, effects=[])],
            ))
            agent.update_files(proj, dict(edits=[dict(path="audio/studio.bus.json", content=valid_bus)]))
            self.assertTrue((proj / "audio/studio.bus.json").is_file())

            for bad in (
                rev.dump(dict(version=1, buses=[])),
                rev.dump(dict(version=1, buses=[dict(name="NoMaster", send="")])),
            ):
                with self.assertRaises(ValueError):
                    agent.update_files(proj, dict(edits=[dict(path="audio/bad.bus.json", content=bad)]))

    def test_scene_schema_exposes_audio_reverb_zone_and_audio_lua(self):
        full = studio_component_schema.reference(compact=False)
        compact = studio_component_schema.reference(compact=True)
        for key in ("audio_player_3d", "audio_reverb_zone", "audio_reactive"):
            self.assertIn(key, compact["components"])
        self.assertIn("occlusion_enabled", full["components"]["audio_player_3d"])
        self.assertIn("genesis.audio_apply_snapshot", full["audio_lua"])
        self.assertIn("genesis.audio_set_bus_ducking", full["audio_lua"])
        self.assertEqual(full["lua_types"]["audio_reverb_zone"], "AudioReverbZone")


if __name__ == "__main__":
    unittest.main()
