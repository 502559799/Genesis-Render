"""Offline CLI/editor template parity checks. No player, GPU or image provider needed."""

import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parent
TEMPLATES = TOOLS / "game_templates"


class GameTemplatesTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def cli(self, *args):
        return subprocess.run(
            [sys.executable, "-B", str(TOOLS / "genesis_cli.py"), *args],
            cwd=self.root,
            env=dict(os.environ, GENESIS_IMAGE_PROVIDER="", GENESIS_IMAGE_API_URL=""),
            check=True, capture_output=True, text=True,
        ).stdout

    def init_project(self, name, *options):
        project = self.root / name
        self.cli("init", project, *options)
        # Prevent validate from invoking an installed genesis_player to dump RTTI.
        result = json.loads(self.cli("validate", project, "--player", self.root / "no-player", "--json"))
        self.assertTrue(result["ok"], result)
        self.assertFalse([w for w in result["warnings"] if "SCRIPT_ASSET_MISSING" in w])
        return project

    def test_shared_sources(self):
        modules = {p.name: p.read_bytes() for p in (TEMPLATES / "lib").glob("*.lua")}
        self.assertEqual(
            modules["studio.lua"].decode("utf-8").strip(),
            "return { speed = 1.0, difficulty = 1.0, points = 10, theme = 'neon' }",
        )
        catalog = json.loads(self.cli("templates", "--json"))
        self.assertEqual({m + ".lua" for m in catalog["modules"]}, set(modules))
        self.assertEqual({t["id"] for t in catalog["templates"]}, {p.stem for p in TEMPLATES.glob("*.lua")})
        for entry in catalog["templates"]:
            archetype = entry["id"]
            with self.subTest(archetype=archetype):
                project = self.init_project(archetype, "--archetype", archetype)
                scripts = project / "scripts"
                main = (scripts / "main.lua").read_bytes()
                self.assertEqual(main, (TEMPLATES / f"{archetype}.lua").read_bytes())
                self.assertIn("__GENESIS_PLAYTEST__", main.decode("utf-8"))
                deps = re.findall(r"""require\(["']lib\.(\w+)["']\)""", main.decode())
                self.assertCountEqual(deps, entry["modules"])
                copied = {p.name: p.read_bytes() for p in (scripts / "lib").glob("*.lua")}
                header, defaults = copied.pop("studio.lua").split(b"\n", 1)
                self.assertEqual(defaults, modules["studio.lua"])
                self.assertEqual(json.loads(header.removeprefix(b"-- Genesis Studio v1 "))["archetype"], archetype)
                self.assertEqual(copied, {m+".lua": modules[m+".lua"] for m in deps if m != "studio"})
                if archetype == "2d_platformer":
                    self.check_level(project, modules["level1_data.lua"].decode("utf-8"))

    def test_optional_modules_and_conflict(self):
        project = self.init_project("extra", "--archetype", "2d_top_down", "--module", "round",
                                    "--module", "pattern")
        lib = project / "scripts/lib"
        self.assertEqual({f.stem for f in lib.glob("*.lua")}, {"studio", "round", "pattern"})
        path = lib / "round.lua"
        path.write_text("custom")
        with self.assertRaises(subprocess.CalledProcessError):
            self.cli("init", project, "--archetype", "2d_reflex")
        self.assertEqual(path.read_text(), "custom")
        for bad in ("../escape", "studio", "unknown"):
            with self.assertRaises(subprocess.CalledProcessError):
                self.cli("init", self.root / "bad", "--module", bad)
            self.assertFalse((self.root / "bad").exists())

    def check_level(self, project, lua):
        # The editor loads the static Lua level; the CLI also exports a JSON map via Asset Hub.
        level = json.loads((project / "maps/level1.tilemap.json").read_text(encoding="utf-8"))
        for key in ("width", "height", "tile_size"):
            self.assertRegex(lua, rf"\b{key}\s*=\s*{level[key]}\b")
        self.assertIn(level["tileset"]["texture"], lua)
        tiles = re.search(r"tiles\s*=\s*\{([^}]*)\}", lua).group(1)
        self.assertEqual([int(t) for t in re.findall(r"\d+", tiles)], level["tiles"])
        objects = re.findall(r'type\s*=\s*"(\w+)",\s*x\s*=\s*([\d.]+),\s*y\s*=\s*([\d.]+)', lua)
        self.assertEqual(
            [(kind, float(x), float(y)) for kind, x, y in objects],
            [(o["type"], o["x"], o["y"]) for o in level["objects"]],
        )

    def test_default_and_custom_fallback(self):
        default = (TEMPLATES / "3d_physics_arcade.lua").read_bytes()
        for project in (self.init_project("default"), self.init_project("custom", "--archetype", "custom")):
            self.assertEqual((project / "scripts/main.lua").read_bytes(), default)

    def test_ui_images_and_horizontal_frames_validate_literal_assets(self):
        project = self.init_project("missing_sheet")
        with (project / "scripts/main.lua").open("a", encoding="utf-8") as script:
            script.write("""
game_ui:spriteFrame('textures/missing_sheet.png', 0, 0, 50, 50, 4, 1)
game_ui:image("textures/missing_bg.png", 0, 0, 640, 360)
game_ui:image("textures/" .. name, 0, 0, 100, 100)
""")
        result = json.loads(self.cli("validate", project, "--player", self.root / "no-player", "--json"))
        missing = [w for w in result["warnings"] if "SCRIPT_ASSET_MISSING" in w]
        self.assertEqual(len(missing), 2)
        self.assertTrue(any("missing_sheet.png" in w for w in missing))
        self.assertTrue(any("missing_bg.png" in w for w in missing))

    def test_javascript_stays_separate(self):
        project = self.init_project("js", "--lang", "js")
        scripts = project / "scripts"
        self.assertFalse(list(scripts.rglob("*.lua")))
        self.assertTrue((scripts / "lib/math_util.js").is_file())
        self.assertIn('require("./lib/math_util")', (scripts / "main.js").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
