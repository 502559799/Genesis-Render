"""Offline publication contract. Browser interaction runs separately in test_web_player.py."""
import contextlib
import io
import json
import shlex
import tempfile
import unittest
from pathlib import Path

from genesis_cli import export_web_bundle
from genesis_pack import write_package


class WebExportTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        root = Path(work.name).resolve()
        self.source = root / "游戏 #2.gpkg"
        self.site = root / "game's web site"
        self.runtime = root / "runtime"
        self.runtime.mkdir()
        for ext, data in {
            "html": b'<head><meta name="genesis-web-player" content="1"><title>Genesis WebGPU Player</title>'
                    b'</head><script src="genesis_web_player.js"></script>GENESIS_DEFAULT_PACKAGE',
            "wasm": b"\0asm\1\0\0\0",
            "js": b"// js",
            "data": b"font",
        }.items():
            (self.runtime / ("genesis_web_player." + ext)).write_bytes(data)
        self.make()

    def make(self, components=None, **extra):
        project = {"window": {"width": 360, "height": 640, "title": "中文 </title><script> &"}}
        scene = {"entities": [{"components": components or {}}]}
        with contextlib.redirect_stdout(io.StringIO()):
            write_package(self.source, {"scene": "main.scene.json", **extra},
                          [("main.scene.json", json.dumps(scene).encode()),
                           ("genesis.project.json", json.dumps(project).encode())])

    def export(self, **options):
        return export_web_bundle(self.source, self.site, self.runtime, **options)

    def test_portrait_and_reexport(self):
        result = self.export()
        self.assertTrue(result["ok"], result)
        self.assertEqual(result["window"]["height"], 640)
        self.assertEqual(shlex.split(result["serve_command"]), ["sh", str(self.site / "serve.sh")])
        self.assertEqual((self.site / "game.gpkg").read_bytes(), self.source.read_bytes())
        page = (self.site / "index.html").read_text()
        self.assertIn("GENESIS_DEFAULT_WIDTH=360", page)
        self.assertIn("中文 &lt;/title&gt;&lt;script&gt; &amp;", page)
        self.assertTrue(self.export(width=480)["ok"])
        self.assertIn("GENESIS_DEFAULT_WIDTH=480", (self.site / "index.html").read_text())

    def test_incomplete_runtime_is_not_a_site(self):
        for item in self.runtime.iterdir():
            data = item.read_bytes()
            item.unlink()
            result = self.export()
            self.assertFalse(result["ok"])
            self.assertIn("build_web_player.sh", result["error"])
            self.assertFalse(self.site.exists())
            item.write_bytes(data)
        (self.runtime / "genesis_web_player.wasm").write_bytes(b"broken")
        self.assertFalse(self.export()["ok"])

    def test_preserve_existing_site_on_failure(self):
        self.assertTrue(self.export()["ok"])
        boot = (self.site / "game.gpkg").read_bytes()
        self.source.write_bytes(boot[:-1])
        self.assertFalse(self.export()["ok"])
        self.assertEqual((self.site / "game.gpkg").read_bytes(), boot)
        self.make()
        for w in (0, -1, True, 8193):
            self.assertFalse(self.export(width=w)["ok"])
        other = self.site / "notes"
        other.write_text("keep")
        self.assertFalse(self.export()["ok"])
        self.assertEqual(other.read_text(), "keep")

    def test_unsupported_payload(self):
        for comp, text in (({"script": {"language": "js"}}, "JavaScript"),
                           ({"camera_capture": {}}, "camera"),
                           ({"video": "intro.mp4"}, "poster")):
            self.make(comp)
            self.assertIn(text, self.export()["error"])
        self.make(script_language="js")
        self.assertIn("V8", self.export()["error"])
        self.make({"camera_capture": {"enabled": False}})
        self.assertTrue(self.export()["ok"])

    def test_nested_output_rejected_before_pack(self):
        project = self.source.parent / "project"
        project.mkdir()
        (project / "genesis.project.json").write_text("{}")
        result = export_web_bundle(project, project / "dist", self.runtime)
        self.assertIn("outside", result["error"])
        self.assertFalse((project / "dist").exists())

    def test_separate_asset_root_preserves_window_in_pack(self):
        project = self.source.parent / "project"
        root = project / "assets"
        (root / "scenes").mkdir(parents=True)
        (root / "scripts").mkdir()
        (root / "scripts/main.lua").write_text("function tick(dt) end")
        (root / "scenes/main.scene.json").write_text('{"entities":[]}')
        window = {"title": "Test", "width": 480, "height": 800}
        (project / "genesis.project.json").write_text(json.dumps({
            "asset_root": "assets", "window": window, "entry_scene": "scenes/main.scene.json"}))
        result = export_web_bundle(project, self.site, self.runtime)
        self.assertTrue(result["ok"], result)
        again = export_web_bundle(Path(result["gpkg"]), project.parent / "again", self.runtime)
        self.assertEqual(again["window"], window)


if __name__ == "__main__":
    unittest.main()
