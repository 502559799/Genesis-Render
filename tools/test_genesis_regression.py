"""Offline checks plus opt-in real Player/Editor regression tests (GENESIS_TEST_RHI=metal)."""
import contextlib
import copy
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

try:
    import numpy as np
    from PIL import Image
except ModuleNotFoundError as exc:
    if __name__ == "__main__":
        print(f"Skipping regression tests, install numpy and Pillow: {exc}")
        sys.exit(77)
    raise unittest.SkipTest("Install numpy and Pillow") from exc

if __package__:
    from . import genesis_regression as reg
else:
    import genesis_regression as reg


def profile():
    return dict(elapsed_ms=51, peak_rss_bytes=100 * 2**20, cpu_asset_bytes=2**20,
                device="Test GPU", dynamic_resolution=False, pipeline="forward",
                frames=[dict(index=i, wall_ms=5, render_ms=3, update_ms=1, gpu_ms=2,
                             gpu_source="timestamp", scene_size=[120, 80], draw_calls=10,
                             triangles=20, gpu_texture_bytes=2**19) for i in range(1, 11)])


class Metrics(unittest.TestCase):
    def test_bounded_heatmap_and_luma(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b, diff = (Path(tmp) / f"{n}.png" for n in ("a", "b", "diff"))
            # Include partial edge blocks. Signed subtraction must catch darkening too.
            pixels = np.zeros((9, 17, 3), dtype=np.uint8)
            pixels[:, :9, :] = 255
            Image.fromarray(pixels).save(a)
            same = reg.visual(a, a, diff, reg.DEFAULTS)
            self.assertEqual((same["ssim"], same["mae"], same["failures"]), (1, 0, []))
            with Image.open(diff) as image:
                self.assertIsNone(image.getbbox())
            pixels[:, :9, :] = 0
            Image.fromarray(pixels).save(b)
            change = reg.visual(a, b, diff, reg.DEFAULTS)
            self.assertEqual(change["worst"], 255)
            self.assertAlmostEqual(change["changed_pct"], 900 / 17)
            self.assertEqual(set(change["failures"]), {"ssim", "mae", "changed_pct"})
            with Image.open(diff) as image:
                self.assertEqual(image.getpixel((0, 0))[0], 255)
                self.assertEqual(image.getpixel((16, 0)), (0, 0, 0))
            Image.new("RGB", (8, 8)).save(b)
            with self.assertRaises(ValueError):
                reg.visual(a, b, diff, reg.DEFAULTS)

    def test_gpu_gaps_and_mismatches(self):
        raw = profile()
        old = reg.summarize(raw, 10)
        self.assertEqual(old["metrics"]["gpu_texture_mib"], .5)
        self.assertAlmostEqual(old["metrics"]["fps"], 10000 / 51)
        for f in raw["frames"][:3]:
            f["gpu_ms"] = None
        new = reg.summarize(raw, 10)
        self.assertIsNone(new["metrics"]["gpu_p50_ms"])
        self.assertIn("GPU timing lost", reg.compare_performance(old, new, reg.DEFAULTS))
        self.assertFalse(reg.compare_performance(new, new, reg.DEFAULTS))
        new["device"] = "Other"
        with self.assertRaises(ValueError):
            reg.compare_performance(old, new, reg.DEFAULTS)
        raw["frames"][3]["index"] = 1
        with self.assertRaises(ValueError):
            reg.summarize(raw, 10)

    def test_relative_and_absolute_thresholds(self):
        old = reg.summarize(profile(), 10)
        now = copy.deepcopy(old)
        now["metrics"].update(update_p50_ms=1.5, frame_p50_ms=6, peak_rss_mib=114)
        self.assertFalse(reg.compare_performance(old, now, reg.DEFAULTS))
        now["metrics"].update(update_p50_ms=1.8, frame_p50_ms=6.5, peak_rss_mib=116)
        self.assertEqual(set(reg.compare_performance(old, now, reg.DEFAULTS)),
                         {"frame_p50_ms", "update_p50_ms", "peak_rss_mib"})
        for key, bad in (("time_pct", -1), ("unknown", 0), ("memory_pct", float("nan")),
                         ("changed_pct", 101), ("min_ssim", 1.01)):
            with self.assertRaises(ValueError):
                reg.limits_from({key: bad})


class Reports(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.scene = self.folder / "test.scene.json"
        self.scene.write_text("{}")
        self.out = self.folder / "reports"
        self.baseline = self.out / "baseline.json"
        self.changed = None
        self.blank = False

    def measure(self, args, backend, folder):
        Image.new("RGB", (80, 64), "magenta" if backend == self.changed else "blue").save(folder / (backend + ".png"))
        return dict(reg.summarize(profile(), 10), blank=self.blank)

    def invoke(self, *options):
        argv = ["regression", *options, str(self.scene), "--out", str(self.out), "--player", sys.executable]
        output = io.StringIO()
        with patch.object(sys, "argv", argv), patch.object(reg, "measure", self.measure), contextlib.redirect_stdout(output):
            code = reg.main()
        return code, json.loads(output.getvalue())

    def test_parity_and_baseline_protection(self):
        self.assertEqual(self.invoke("compare", "--all-backends")[0], 2)
        self.assertEqual(self.invoke("record", "--all-backends")[0], 0)
        original = self.baseline.read_bytes()
        self.assertEqual(self.invoke("record", "--all-backends")[0], 2)
        self.assertEqual(self.invoke("compare", "--all-backends", "--width", "1280")[0], 2)
        self.assertEqual(self.invoke("compare", "--all-backends")[0], 0)
        self.changed = "vulkan"
        code, doc = self.invoke("compare", "--all-backends")
        self.assertEqual(code, 1)
        self.assertIn("parity changed_pct", doc["results"]["vulkan"]["failures"])
        self.assertEqual(doc, json.loads((self.out / "latest.json").read_text()))
        self.assertTrue((self.out / doc["run"] / "vulkan.parity.png").is_file())
        self.assertEqual(self.invoke("record", "--replace", "--all-backends")[0], 1)
        self.assertEqual(self.baseline.read_bytes(), original)

    def test_blank_and_missing_images(self):
        self.blank = True
        self.assertEqual(self.invoke("record", "--backend", "metal")[0], 1)
        self.assertFalse(self.baseline.exists())
        self.blank = False
        code, doc = self.invoke("record", "--backend", "metal")
        self.assertEqual(code, 0)
        (self.out / doc["run"] / "metal.png").unlink()
        self.assertEqual(self.invoke("compare", "--backend", "metal")[0], 2)


@unittest.skipUnless(os.environ.get("GENESIS_TEST_RHI"), "set GENESIS_TEST_RHI for desktop integration")
class Desktop(unittest.TestCase):
    def test_real_player_and_editor(self):
        root = reg.REPO_ROOT
        be = os.environ["GENESIS_TEST_RHI"]
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for kind, name in (("scripts", "relay_arena.lua"), ("scenes", "relay_arena.scene.json")):
                (directory / kind).mkdir()
                shutil.copy(root / "assets" / kind / name, directory / kind / name)
            scene = directory / "scenes/relay_arena.scene.json"
            out = directory / "reports"

            def run(mode, expected):
                proc = subprocess.run([sys.executable, str(root / "tools/genesis_regression.py"), mode, str(scene),
                                       "--out", str(out), "--backend", be], text=True, capture_output=True, timeout=150)
                self.assertEqual(proc.returncode, expected, proc.stdout + proc.stderr)
                return json.loads(proc.stdout)["results"][be]

            run("record", 0)
            baseline = (out / "baseline.json").read_bytes()
            self.assertFalse(run("compare", 0)["diff"]["failures"])
            script = directory / "scripts/relay_arena.lua"
            original = script.read_text()
            script.write_text(original.replace("function tick(dt)",
                "function tick(dt)\n  local n=0\n  for i=1,180000 do n=n+math.sin(i) end"))
            slow = run("compare", 1)
            self.assertIn("update_p50_ms", slow["failures"])
            self.assertFalse(slow["diff"]["failures"])
            script.write_text(original)
            data = json.loads(scene.read_text())
            next(m for m in data["materials"] if m["name"] == "Court")["base_color"] = [.33, .024, .14, 1]
            scene.write_text(json.dumps(data))
            self.assertIn("changed_pct", run("compare", 1)["failures"])
            self.assertEqual((out / "baseline.json").read_bytes(), baseline)
            shot = directory / "editor.png"
            subprocess.run([str(root / "build/bin/genesis_editor"), "--backend", be, "--headless",
                            "--regression-dir", str(out), "--frames", "12", "--screenshot", str(shot)],
                           cwd=root, check=True, timeout=120)
            # All three preview textures, not just the shell of the Editor window.
            with Image.open(shot) as image:
                r, g, b = np.asarray(image.convert("RGB")).transpose(2, 0, 1)
                self.assertGreater(((r > 230) & (g > 155) & (b < 90)).sum(), 1000)
                self.assertGreater(((r > 100) & (g < 80) & (b > 90)).sum(), 1000)
                self.assertGreater(((r < 75) & (g > 150) & (b > 190)).sum(), 200)


if __name__ == "__main__":
    unittest.main()
