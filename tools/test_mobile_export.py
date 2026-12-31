"""Mobile packaging regression tests; no SDK or connected device required."""
import contextlib
import gzip
import importlib.util
import io
import json
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zipfile
import zlib
from pathlib import Path
from unittest.mock import patch

try:
    from PIL import Image
except ImportError:
    if __name__ == "__main__":
        print("Mobile export tests require Pillow")
        sys.exit(77)
    raise unittest.SkipTest("Mobile export tests require Pillow")

import genesis_mobile as mobile
from genesis_pack import read_package, write_package
from mobile_assets import prepare_package
from mobile_splats import progressive_spz


def _spz(version, degree):
    # Duplicate positions compete on alpha. Two distant cells must both
    # survive before a redundant third point, regardless of file ordering.
    xs = [-8, -8, -8, 8, 8, 8, 0]
    n = len(xs)
    header = struct.pack("<4sIIBBBB", b"NGSP", version, n, degree, 0, 1, 0)
    positions = [struct.pack("<3e", x, 0, 0) if version == 1 else
                 x.to_bytes(3, "little", signed=True) + bytes(6) for x in xs]
    attrs = [positions, [bytes([v]) for v in (10, 40, 90, 20, 70, 50, 0)],
             [bytes([i, 120, 128]) for i in range(n)], [bytes([102] * 3)] * n,
             [bytes([i] * (4 if version == 3 else 3)) for i in range(n)],
             [bytes([i + 10] * (3 * degree * (degree + 2))) for i in range(n)]]
    return header, attrs


@unittest.skipUnless(importlib.util.find_spec("numpy"), "Optional mobile SPZ LOD requires NumPy")
class MobileSplatTest(unittest.TestCase):
    def test_nested_prefix_and_all_fields_across_versions(self):
        for version in (1, 2, 3):
            for degree in range(4):
                header, attrs = _spz(version, degree)
                def payload(order):
                    return (header[:8] + struct.pack("<I", len(order)) + header[12:] +
                            b"".join(attr[i] for attr in attrs for i in order))
                raw = payload(range(7))
                for source in (raw, gzip.compress(raw)):
                    for cap, ids in [(1, [2]), (2, [2, 4]), (5, [2, 4, 5, 1, 3]), (9, [2, 4, 5, 1, 3, 0])]:
                        with self.subTest(version=version, degree=degree, cap=cap):
                            blob, before, after = progressive_spz(source, cap)
                            self.assertEqual((before, after), (7, len(ids)))
                            self.assertEqual(gzip.decompress(blob) if source != raw else blob, payload(ids))
                            self.assertEqual(progressive_spz(source, cap)[0], blob)

    def test_degenerate_input_and_invalid_streams(self):
        header, attrs = _spz(1, 0)
        attrs[0] = [bytes(6)] * 6 + [struct.pack("<3e", float("inf"), 0, 0)]
        attrs[1] = [bytes([255])] * 7
        raw = header + b"".join(x for attr in attrs for x in attr)
        self.assertEqual(progressive_spz(raw, 9)[2], 6)
        for cap in (0, -1, True, 1 << 32):
            with self.assertRaises(ValueError):
                progressive_spz(raw, cap)
        for bad in (b"", raw[:-1], raw + b"x", gzip.compress(raw)[:-1], gzip.compress(raw) * 2,
                    raw[:4] + bytes([4]) + raw[5:], raw[:12] + bytes([4]) + raw[13:],
                    raw[:14] + bytes([2]) + raw[15:], header + bytes(len(raw) - 16)):
            with self.assertRaises(ValueError):
                progressive_spz(bad, 3)


class MobileExportTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.package = self.root / "old #3.gpkg"
        self.copy = self.root / "converted.gpkg"
        self.icon = self.root / "test.png"
        Image.new("RGBA", (64, 64), "red").save(self.icon)

    def make(self, components, **extra):
        scene = {"name": "中文 & Test", "entities": [{"components": components}]}
        files = {"scenes/level.scene.json": json.dumps(scene).encode(),
                 "textures/sheet.png": self.icon.read_bytes(),
                 "scripts/game.lua": b"-- untouched"}
        meta = {"entry_scene": "scenes/level.scene.json", "name": "Test",
                "files": [{"path": k, "size": len(v)} for k, v in files.items()], **extra}
        with contextlib.redirect_stdout(io.StringIO()):
            write_package(self.package, meta, files.items())

    def cli(self, *args, success=True):
        result = subprocess.run([sys.executable, "-B", mobile.ROOT / "tools/genesis_cli.py",
                                 "export-mobile", self.package, "--platform", "android", "--check-only", *args],
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 0 if success else 1, result.stderr)
        return json.loads(result.stdout) if success else result.stderr

    def test_module_selection_scans_the_whole_fixed_package(self):
        self.make({})
        original = self.package.read_bytes()
        self.assertEqual(self.cli()["modules"]["removed"], [])
        self.assertEqual(self.cli("--modules", "auto")["modules"]["kept"], [])
        self.assertEqual(self.package.read_bytes(), original)
        scene = "scenes/main.scene.json"
        files = {scene: b'{"entities":[]}', "scripts/load.lua": b"-- load other scenes later"}
        for codec in ("raw", "draco", "meshopt"):
            name = f"models/iris_{codec}.glb"
            files[name] = (mobile.ROOT / "assets" / name).read_bytes()
            with contextlib.redirect_stdout(io.StringIO()):
                write_package(self.package, {"scene": scene}, files.items())
            plan = self.cli("--modules", "auto")["modules"]
            if codec == "raw":
                self.assertEqual(plan["kept"], [])
            else:
                self.assertEqual(plan["required_by"][codec], name)
        self.assertEqual(plan["kept"], ["draco", "meshopt", "ktx2"])
        self.assertEqual(plan["removed"], ["builtin"])
        self.package = mobile.ROOT / "assets/packages/gomoku.gpkg"
        self.assertIn("builtin", self.cli("--modules", "auto")["modules"]["kept"])

    def test_uncertain_models_keep_decoders_and_ktx2_is_not_extension_only(self):
        for name, data in (("damaged.glb", b"glTF"), ("bad.gltf", b"{}")):
            plan = mobile.ModulePlan("auto")
            plan.observe(name, data)
            self.assertEqual(plan.report()["removed"], ["builtin"])
        for name, data in (("later.KTX2", b""), ("image.bin", b"123" + bytes.fromhex("ab4b5458203230bb0d0a1a0a")),
                           ("asset.gltf", b'{"asset":{},"buffers":[{"uri":"data:application/octet-stream;base64,AA=="}]}')):
            plan = mobile.ModulePlan("auto")
            plan.observe(name, data)
            self.assertEqual(plan.report()["kept"], ["ktx2"])

    def test_product_size_is_distinct_from_archive_entry_sizes(self):
        for suffix, base in ((".apk", ""), (".aab", "base/"), (".ipa", "Payload/GenesisMobile.app/")):
            product = self.root / ("export" + suffix)
            with zipfile.ZipFile(product, "w", zipfile.ZIP_DEFLATED) as z:
                if suffix == ".ipa":
                    z.writestr(base + "GenesisMobile", b"x" * 4096)
                else:
                    for lib in ("libmain.so", "libSDL2.so"):
                        z.writestr(base + "lib/arm64-v8a/" + lib, b"x" * 2048)
                    base += "assets/genesis/"
                z.writestr(base + "boot.gpkg", b"abc")
                z.writestr(base + "DejaVuSans.ttf", b"font")
            self.assertEqual(mobile.product_sizes(product),
                             dict(product=product.stat().st_size, native=4096, package=3, font=4))

    def test_effect_tier_is_independent_of_resolution(self):
        self.make({})
        original = self.package.read_bytes()
        self.assertEqual(self.cli()["tier"], "scene")
        result = self.cli("--tier", "low", "--quality", "quality")
        self.assertEqual((result["quality"], result["tier"]), ("quality", "low"))
        self.assertEqual(original, self.package.read_bytes())

    @unittest.skipUnless(importlib.util.find_spec("numpy"), "Optional mobile SPZ LOD requires NumPy")
    def test_progressive_export_is_opt_in_and_preserves_sources(self):
        header, attrs = _spz(3, 3)
        cloud = gzip.compress(header + b"".join(x for attr in attrs for x in attr))
        scene = "scenes/main.scene.json"
        name = "splats/cloud.SPZ"
        nodes = [{"components": {"gaussian": {"source_path": "res://" + name, "lod_distance": 4}}},
                 {"components": {"gaussian_splat": {"path": name, "max_splats": 2}}}]
        def pack():
            files = {scene: json.dumps({"entities": nodes}).encode(), name: cloud, "other.spz": b"unreferenced"}
            with contextlib.redirect_stdout(io.StringIO()):
                write_package(self.package, {"scene": scene, "files": [{"path": name, "size": len(cloud)}]},
                              files.items())
            return files
        original = pack()
        source = self.package.read_bytes()
        self.assertEqual(prepare_package(self.package, self.copy)[0], self.package)
        self.assertFalse(self.copy.exists())
        self.assertEqual(len(self.cli("--splat-lod", "3")["migrations"]), 1)
        self.assertIn("positive", self.cli("--splat-lod", "0", success=False))
        path, _, _, changes = prepare_package(self.package, self.copy, splat_lod=3)
        self.assertEqual((path, len(changes)), (self.copy, 1))
        self.assertEqual(self.package.read_bytes(), source)
        manifest, entries, payload = read_package(path)
        original[name] = progressive_spz(cloud, 3)[0]
        self.assertEqual(json.loads(manifest)["files"][0]["size"], len(original[name]))
        for key, off, size, _, crc, method in entries:
            data = payload[off:off + size]
            data = zlib.decompress(data) if method else data
            self.assertEqual(data, original[key])
            self.assertEqual(zlib.crc32(data), crc)
        nodes[1]["components"]["gaussian_splat"]["sort"] = False
        pack()
        self.assertIn("file order", self.cli("--splat-lod", "3", success=False))
        self.make({})
        self.assertIn("referencing an SPZ", self.cli("--splat-lod", "3", success=False))

    def test_migration_is_lossless_and_idempotent(self):
        self.make({"sprite_animation": {"size": [10, 20], "columns": 2, "texture": "res://textures/sheet.png"},
                   "ui_layout": {"size": [100, 200]}})
        original = self.package.read_bytes()
        path, title, app_id, changes = prepare_package(self.package, self.copy)
        self.assertEqual(path, self.copy)
        self.assertEqual(title, "中文 & Test")
        self.assertEqual(len(changes), 1)
        self.assertEqual(original, self.package.read_bytes())
        manifest, entries, data = read_package(path)
        sizes = {f["path"]: f["size"] for f in json.loads(manifest)["files"]}
        blobs = {}
        for name, off, stored, raw, crc, method in entries:
            blob = data[off:off + stored]
            blobs[name] = zlib.decompress(blob) if method else blob
            self.assertEqual(len(blobs[name]), sizes[name])
            self.assertEqual(zlib.crc32(blobs[name]), crc)
        c = json.loads(blobs["scenes/level.scene.json"])["entities"][0]["components"]
        self.assertEqual(c["sprite_animation"]["size"], 10)
        self.assertEqual(c["ui_layout"]["size"], [100, 200])
        self.assertEqual(blobs["scripts/game.lua"], b"-- untouched")
        self.assertEqual(prepare_package(self.copy, self.root / "unused"), (path, title, app_id, []))

    def test_ambiguous_size_or_missing_texture_fails_early(self):
        for size in ([1, 2], [True, 1], [-1, -1], [1], "2", 1e60):
            self.make({"sprite": {"size": size, "texture": "textures/sheet.png"}})
            with self.assertRaisesRegex(ValueError, "sprite.size"):
                prepare_package(self.package, self.copy)
        self.make({"sprite": {"width": [1, 1], "texture": "absent.png"}})
        with self.assertRaisesRegex(ValueError, "sprite.width"):
            prepare_package(self.package, self.copy)
        self.assertFalse(self.copy.exists())

    def test_incompatible_scripts_media_and_bad_crc(self):
        self.make({}, script_language="javascript")
        with self.assertRaisesRegex(ValueError, "V8"):
            prepare_package(self.package, self.copy)
        self.make({"video_player": "media/a.mp4"})
        with self.assertRaisesRegex(ValueError, "missing packaged video media/a.mp4"):
            prepare_package(self.package, self.copy)
        self.make({})
        raw = bytearray(self.package.read_bytes())
        raw[-1] ^= 1
        self.package.write_bytes(raw)
        with self.assertRaisesRegex(ValueError, "CRC"):
            prepare_package(self.package, self.copy)

    def test_cli_defaults_and_overrides_without_native_sdk(self):
        self.make({})
        defaults = self.cli()
        explicit = self.cli("--app-name", "另一个名字", "--icon", self.icon)
        self.assertEqual(defaults["app_id"], explicit["app_id"])
        self.assertEqual(defaults["app_name"], "中文 & Test")
        self.assertEqual(explicit["app_name"], "另一个名字")
        self.assertEqual(self.cli("--app-id", "org.example.game")["app_id"], "org.example.game")
        self.assertIn("Invalid application ID", self.cli("--app-id", "bad id", success=False))
        self.assertIn("--install", self.cli("--install", success=False))
        self.assertIn("--device", self.cli("--device", "serial", success=False))

    def test_aar_preflight_and_host_options(self):
        self.make({})
        bundled = self.cli("--format", "aar", "--profile", "--modules", "auto")
        self.assertEqual(bundled["game_asset"], "bundled")
        self.assertGreater(bundled["mobile_package_bytes"], 0)
        self.assertNotIn("app_id", bundled)
        self.assertTrue(bundled["profile"])
        for options in (("--platform", "ios"), ("--install",), ("--app-id", "org.other.host"),
                        ("--app-name", "Host"), ("--icon", self.icon), ("--signing-config", "unused"),
                        ("--version", "1"), ("--build-number", "1")):
            self.assertIn("Mobile export failed", self.cli("--format", "aar", *options, success=False))
        self.make({}, script_language="javascript")
        self.assertIn("V8", self.cli("--format", "aar", success=False))

    def test_only_a_full_aar_can_omit_the_game(self):
        cli = [sys.executable, "-B", mobile.ROOT / "tools/genesis_cli.py",
               "export-mobile", "--platform", "android", "--check-only"]
        sdk = json.loads(subprocess.check_output([*cli, "--format", "aar"]))
        self.assertEqual(sdk["game_asset"], "host")
        self.assertEqual(sdk["mobile_package_bytes"], 0)
        self.assertEqual(sdk["modules"]["removed"], [])
        for options in ([], ["--format", "aar", "--modules", "auto"], ["--format", "aab"]):
            run = subprocess.run([*cli, *options], capture_output=True, text=True)
            self.assertEqual(run.returncode, 1)
            self.assertIn("Mobile export failed", run.stderr)

    def test_aar_contents_and_cached_payload_isolation(self):
        for name in ("org/genesis/player/GenesisActivity", "org/libsdl/app/SDLActivity"):
            path = self.root / "classes" / (name + ".class")
            path.parent.mkdir(parents=True)
            path.write_bytes(b"class")
        for name in ("libSDL2.so", "libgenesis_player.so", "libmain.so", "classes.dex", "genesis-debug.p12",
                     "LICENSE.txt", "DejaVuSans.ttf", "boot.gpkg"):
            (self.root / name).write_bytes(name.encode())
        out = self.root / "out"
        out.mkdir()
        ns = "{http://schemas.android.com/apk/res/android}"
        for bundled in (True, False):
            product = mobile.android_library(self.root, self.root, self.root, out, bundled)
            sizes = mobile.product_sizes(product)
            self.assertEqual(sizes["package"], len("boot.gpkg") if bundled else 0)
            self.assertEqual(sizes["native"], len("libSDL2.solibgenesis_player.so"))
            with zipfile.ZipFile(product) as aar:
                self.assertEqual("assets/genesis/boot.gpkg" in aar.namelist(), bundled)
                self.assertFalse(any(n.endswith((".dex", ".p12", "libmain.so")) for n in aar.namelist()))
                self.assertIn(b"org.libsdl.app", aar.read("proguard.txt"))
                with zipfile.ZipFile(io.BytesIO(aar.read("classes.jar"))) as jar:
                    self.assertIn("org/genesis/player/GenesisActivity.class", jar.namelist())
                manifest = ET.fromstring(aar.read("AndroidManifest.xml"))
                self.assertEqual(manifest.find("uses-sdk").get(ns + "minSdkVersion"), "28")
                self.assertIsNone(manifest.find(".//intent-filter"))
                self.assertFalse(manifest.find("application").attrib)
                activity = manifest.find("application/activity")
                self.assertEqual(activity.get(ns + "exported"), "false")
                self.assertEqual(activity.get(ns + "name"), "org.genesis.player.GenesisActivity")

    def test_project_and_package_identity_and_preservation(self):
        project = self.root / "Game #1"
        for folder in ("scenes", "scripts", "textures"):
            (project / folder).mkdir(parents=True)
        (project / "genesis.project.json").write_text(json.dumps({
            "name": "draft", "entry_scene": "scenes/main.scene.json", "storage_namespace": "unique_game"
        }))
        (project / "scripts/main.lua").write_text("function tick() end")
        (project / "textures/icon.png").write_bytes(self.icon.read_bytes())
        scene = project / "scenes/main.scene.json"
        raw = json.dumps({"name": "游戏", "entities": [{"components": {
            "sprite": {"texture": "textures/icon.png", "size": [2, 2]}}}]}).encode()
        scene.write_bytes(raw)
        cli = [sys.executable, "-B", mobile.ROOT / "tools/genesis_cli.py"]
        subprocess.run([*cli, "pack", project, "-o", self.package], check=True, capture_output=True)
        saved = self.package.read_bytes()
        from_project = json.loads(subprocess.check_output(
            [*cli, "export-mobile", project, "--platform", "ios", "--check-only"]))
        from_package = self.cli()
        for field in ("app_id", "app_name", "migrations"):
            self.assertEqual(from_project[field], from_package[field])
        self.assertEqual(len(from_project["migrations"]), 1)
        self.assertEqual(scene.read_bytes(), raw)
        self.assertEqual(self.package.read_bytes(), saved)

    def test_launcher_name_icon_and_xml_escaping(self):
        title = '苹果 & "测试"'
        icon = mobile.load_icon(self.icon)
        with patch.object(mobile, "run") as build:
            mobile.android_resources(self.root, self.root, title, icon)
            build.assert_called_once()
        app = ET.parse(self.root / "AndroidManifest.xml").find("application")
        self.assertEqual(app.get("{http://schemas.android.com/apk/res/android}label"), title)
        self.assertTrue((self.root / "res/mipmap-xxxhdpi/game_icon.png").is_file())
        (self.root / "Info.plist").write_bytes(plistlib.dumps({"CFBundleIdentifier": "org.example.game"}))
        mobile.ios_resources(self.root, title, icon)
        info = plistlib.loads((self.root / "Info.plist").read_bytes())
        self.assertEqual(info["CFBundleDisplayName"], title)
        self.assertEqual(info["CFBundleIdentifier"], "org.example.game")
        self.assertIn("CFBundleIcons~ipad", info)

    def test_install_requires_unambiguous_target_and_never_uninstalls(self):
        with patch.object(subprocess, "check_output", return_value="a\tdevice\nb\tdevice\nc\toffline\n"):
            with self.assertRaisesRegex(ValueError, "Select one"):
                mobile.installation_target("android", None, self.root)
            self.assertEqual(mobile.installation_target("android", "b", self.root), "b")
        with patch.object(mobile, "run", side_effect=OSError("install declined")) as run:
            with self.assertRaises(OSError):
                mobile.install("android", self.root, "b", self.package, "org.example.game")
            run.assert_called_once_with(self.root / "platform-tools/adb", "-s", "b", "install", "-r", self.package)


if __name__ == "__main__":
    unittest.main()
