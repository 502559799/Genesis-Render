"""Real controller inputs, native contacts, storage and isolated gpkg parity."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from genesis_mcp_server import GenesisMcpServer
from studio_checks import _compare_frame, _play, verify


GAME = Path(__file__).resolve().parents[1] / "games/ion_overpass"
BACKEND = os.environ.get("GENESIS_STUDIO_GPU")


def key(name, frames=1):
    return dict(type="press", key=name, frames=frames)


def wait(frames):
    return dict(type="wait", frames=frames)


def tap(name):
    return dict(type="click_button", id=name)


class IonOverpassTest(unittest.TestCase):
    def test_project(self):
        manifest = json.loads((GAME / "genesis.project.json").read_text())
        scene = json.loads((GAME / manifest["entry_scene"]).read_text())
        entities = {item["name"]: item for item in scene["entities"]}
        self.assertEqual(len(entities), len(scene["entities"]))
        self.assertTrue(entities["Pilot"]["components"]["collider"]["is_trigger"])
        for item in entities.values():
            if "parent" in item:
                self.assertIn(item["parent"], entities)
            if "model" in item.get("mesh", {}):
                self.assertTrue((GAME / item["mesh"]["model"]).is_file())
            if "audio_player" in item.get("components", {}):
                self.assertTrue((GAME / item["components"]["audio_player"]["stream"]).is_file())


@unittest.skipUnless(BACKEND, "set GENESIS_STUDIO_GPU to a built backend")
class DriveTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.project = self.work / "game"
        shutil.copytree(GAME, self.project, ignore=shutil.ignore_patterns(".*", "*.gpkg"))
        self.server = GenesisMcpServer()
        self.addCleanup(self.server.shutdown)

    def call(self, operation, **kwargs):
        result = self.server.call_tool("genesis_playtest_" + operation, kwargs)
        self.assertTrue(result.get("ok"), result)
        for field in ("script_errors", "last_scene_error", "snapshot_error", "missing_glyphs"):
            self.assertFalse(result.get(field), result.get(field))
        return result

    def start(self):
        opened = self.call("open", project=str(self.project), headless=True, backend=BACKEND,
                           width=640, height=360, fixed_dt=1/60, seed=42)
        self.sid = opened["session_id"]
        self.assertEqual(opened["physics_bodies"], 8)
        self.assertEqual(opened["snapshot"]["phase"], "title")
        return opened["snapshot"]

    def act(self, *actions):
        self.call("act", session_id=self.sid, actions=list(actions))
        self.info = self.call("inspect", session_id=self.sid)
        return self.info["snapshot"]

    def test_controls_pause_collision_and_record(self):
        self.start()
        self.assertEqual(self.act(tap("start"))["phase"], "play")
        self.assertGreaterEqual(self.info["active_voices"], 2)
        frozen = self.act(key("escape"))
        self.assertEqual(frozen["phase"], "paused")
        self.assertEqual(self.info["active_voices"], 0)
        self.assertEqual(self.act(key("d", 5), wait(12)), frozen)
        self.assertEqual(self.act(tap("resume"))["phase"], "play")
        self.assertTrue(self.act(key("m"))["muted"])
        self.assertEqual(self.info["active_voices"], 0)
        self.assertFalse(self.act(tap("sound"))["muted"])
        self.assertGreaterEqual(self.info["active_voices"], 2)
        charged = self.act(dict(type="click", x=565, y=325, frames=14))
        self.assertLess(charged["energy"], .95)
        self.assertGreater(self.act(wait(12))["energy"], charged["energy"])
        self.assertGreater(self.act(dict(type="click", x=530, y=210, frames=12))["x"], .7)
        self.assertLess(self.act(key("a", 29))["x"], -.3)
        self.assertAlmostEqual(self.act(key("r"))["x"], 0)
        crash = self.act(wait(179))
        self.assertEqual(crash["phase"], "over")
        self.assertGreater(self.info["physics_contacts"], 0)
        self.assertEqual(crash["best"], crash["score"])
        self.assertGreaterEqual(crash["passed"], 2)
        self.assertEqual(self.act(tap("retry"))["phase"], "play")
        self.call("close", session_id=self.sid)
        save = json.loads((self.project / ".genesis_save/ion_overpass.json").read_text())
        self.assertEqual(save["distance"], crash["best"])
        self.assertFalse(save["muted"])
        self.assertEqual(self.start()["best"], crash["best"])

    def test_near_miss_and_recycling(self):
        self.start()
        run = self.act(key("space"), key("a", 11), key("w", 14), wait(40))
        self.assertEqual(run["phase"], "play")
        self.assertEqual(run["close"], 1)
        self.assertGreater(run["energy"], .99)
        later = self.act(key("a", 14), wait(123))
        self.assertEqual(later["phase"], "play")
        self.assertGreaterEqual(later["passed"], 3)
        self.assertLess(later["traffic"], -50)
        self.assertGreater(later["score"], 110)

    def test_package(self):
        result = verify(self.server, self.project, self.work / "checks", BACKEND,
                        [tap("start"), key("w", 15), key("escape"), key("p"), key("a", 10)], print)
        self.assertEqual(result["after"]["phase"], "play")
        self.assertLess(result["after"]["x"], 0)
        self.assertEqual(result["visual_checks"]["frames_checked"], 2)
        self.assertLessEqual(result["visual_checks"]["package_frame_delta"], 2)
        self.assertFalse(self.server.sessions)

    def test_editor_export(self):
        # The editor serializes the live world; unlike CLI pack it doesn't
        # just bundle the original scene. Compare in motion, not just a menu.
        editor = Path(self.server.player_bin).with_name("genesis_editor")
        standalone = self.work / "standalone"
        standalone.mkdir()
        package = standalone / "editor.gpkg"
        exported = subprocess.run(
            [editor, "--backend", BACKEND, "--headless", "--workspace", "game",
             "--scene", self.project / "scenes/main.scene.json", "--export-package", package],
            env={**os.environ, "TMPDIR": str(self.work)}, timeout=90,
            capture_output=True, text=True)
        self.assertEqual(exported.returncode, 0, exported.stdout + exported.stderr)
        actions = [key("enter"), key("escape"), wait(3), key("p"), key("d", 6), key("w", 11)]
        source = _play(self.server, BACKEND, actions, self.work / "scene.png", project=str(self.project))
        self.project.rename(self.work / "offline")
        replay = _play(self.server, BACKEND, actions, self.work / "export.png",
                       package=str(package), asset_root=str(standalone))
        self.assertEqual(source[:2], replay[:2])
        self.assertEqual(replay[1]["phase"], "play")
        self.assertGreater(replay[1]["x"], 0)
        for i, (a, b) in enumerate(zip(source[3], replay[3], strict=True), 1):
            self.assertLessEqual(_compare_frame(a, b, i), 2)


if __name__ == "__main__":
    unittest.main()
