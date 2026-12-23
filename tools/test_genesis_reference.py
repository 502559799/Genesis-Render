"""Offline checks for the shared Web / native reference rig. No network or GPU."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

try:
    import numpy as np
    from PIL import Image
except ModuleNotFoundError as exc:
    if __name__ == "__main__":
        print(f"Install NumPy and Pillow to run this test: {exc}")
        sys.exit(77)
    raise unittest.SkipTest("Requires NumPy and Pillow") from exc

if __package__:
    from . import genesis_reference as ref
else:
    import genesis_reference as ref


class Reference(unittest.TestCase):
    def test_transform_and_lights(self):
        m = ref.matrix(dict(euler=[0, 90, 0], position=[1, 2, 3], scale=[2, 3, 4]))
        np.testing.assert_allclose(m @ [1, 0, 0, 1], [1, 2, 1, 1], atol=1e-7)
        spec, assets = ref.fixture("helmet")
        self.assertEqual(spec["camera"]["eye"], [0, 0, 4])
        self.assertIn("models/DamagedHelmet.glb", assets)
        np.testing.assert_allclose(spec["lights"][0]["direction"], [.417582, -.615661, -.668271], atol=1e-6)
        self.assertEqual(spec["ibl"], .65)

    def test_geometry_and_determinism(self):
        a = ref.gallery()
        self.assertEqual(a, ref.gallery())
        magic, version, size, length = struct.unpack_from("<4sIII", a)
        self.assertEqual((magic, version, size), (b"glTF", 2, len(a)))
        doc = json.loads(a[20:20+length])
        self.assertEqual(len(a)-length-28, doc["buffers"][0]["byteLength"])
        self.assertIn("KHR_materials_transmission", doc["extensionsUsed"])
        self.assertIn("KHR_materials_clearcoat", doc["extensionsUsed"])
        self.assertIn("KHR_materials_sheen", doc["extensionsUsed"])
        for view in doc["bufferViews"]:
            data = np.frombuffer(a, dtype="<f4", offset=length+28+view["byteOffset"], count=view["byteLength"]//4)
            self.assertTrue(np.isfinite(data).all())
            np.testing.assert_allclose(np.linalg.norm(data.reshape(-1, 6)[:, 3:], axis=1), 1., atol=1e-5)

    def test_changed_inputs_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.json"
            data = json.loads(ref.STUDIO.read_text())
            data["render"]["exposure"] = 3
            path.write_text(json.dumps(data))
            with patch.object(ref, "STUDIO", path), self.assertRaisesRegex(ValueError, "exposure"):
                ref.fixture("helmet")
            with patch.object(ref, "KTX", path), self.assertRaisesRegex(ValueError, "IBL"):
                ref.fixture("helmet")
            with self.assertRaisesRegex(ValueError, "Missing"):
                ref.dependency(Path(tmp), "three", False)
            (Path(tmp) / f"three-{ref.PACKAGES['three'][0]}.tgz").write_bytes(b"corrupt")
            with self.assertRaisesRegex(ValueError, "Integrity"):
                ref.dependency(Path(tmp), "three", False)

    def test_consistent_staging(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            def publish(package, dest, runtime, w, h):
                self.assertEqual((w, h), ref.SIZE)
                ref.genesis_pack.cmd_extract(package, dest)
                return {"ok": True}

            with patch.object(ref.genesis_web, "publish", publish):
                ref.stage(root, root, "helmet", {"three": {"test.js": b""}, "filament": {"test.js": b""}})
            for engine in ("three", "filament"):
                self.assertEqual((root / engine / "model.glb").read_bytes(),
                                 (root / "genesis/models/DamagedHelmet.glb").read_bytes())
            self.assertEqual((root / "three/light.hdr").read_bytes(),
                             (root / "genesis/textures/small_equirect.hdr").read_bytes())

    def test_alignment_and_color_are_separate(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            s = np.zeros((540, 960, 3), dtype=np.uint8)
            s[90:450, 250:710] = [10, 20, 120]
            Image.fromarray(s).save(folder / "genesis.png")
            s[90:450, 250:710] = [130, 20, 120]
            Image.fromarray(s).save(folder / "three.png")
            values = ref.compare(folder, "three")
            self.assertEqual(values["iou"], 1.)
            self.assertEqual(values["foreground_mae"], 40.)
            self.assertNotIn("failures", values)
            Image.fromarray(np.roll(s, 100, axis=1)).save(folder / "three.png")
            with self.assertRaisesRegex(ValueError, "IoU"):
                ref.compare(folder, "three")
            Image.new("RGB", ref.SIZE).save(folder / "three.png")
            with self.assertRaisesRegex(ValueError, "blank"):
                ref.compare(folder, "three")
            Image.new("RGB", (16, 16)).save(folder / "three.png")
            with self.assertRaisesRegex(ValueError, "dimensions"):
                ref.compare(folder, "three")


if __name__ == "__main__":
    unittest.main()
