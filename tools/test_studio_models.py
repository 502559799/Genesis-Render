"""Offline model checks. Set GENESIS_STUDIO_TEST_BACKEND=metal to also run the existing Player."""
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

import genesis_pack
import studio_models as models
import studio_revision as rev


ROOT = Path(__file__).resolve().parents[1]
PLAYER = ROOT / "build/bin/genesis_player"
BACKEND = os.environ.get("GENESIS_STUDIO_TEST_BACKEND")
HERO = "models/Hero-1.glb"
ENTITY = {"name": "Hero", "mesh": {"model": HERO, "auto_normalize_size": 1.8, "ground_align": True}}


def fixture():
    """One triangle, one weighted joint and a two-key translation track."""
    doc = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0, 1]}],
        "nodes": [{"mesh": 0, "skin": 0}, {"children": [2]}, {"name": "mixamorig:Hips"}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "JOINTS_0": 1, "WEIGHTS_0": 2},
                                    "indices": 3}]}],
        "skins": [{"joints": [2]}],
        "animations": [{"name": "Armature|mixamo.com|Layer0", "samplers": [{"input": 4, "output": 5}],
                        "channels": [{"sampler": 0, "target": {"node": 2, "path": "translation"}}]}],
        "accessors": [], "bufferViews": [],
    }
    blob = bytearray()
    for kind, count, component, data in (
        ("VEC3", 3, 5126, struct.pack("<9f", 0, 0, 0, 1, 0, 0, 0, 1, 0)),
        ("VEC4", 3, 5121, bytes(12)),
        ("VEC4", 3, 5121, bytes([255, 0, 0, 0] * 3)),
        ("SCALAR", 3, 5123, struct.pack("<3H", 0, 1, 2)),
        ("SCALAR", 2, 5126, struct.pack("<2f", 0, 1)),
        ("VEC3", 2, 5126, struct.pack("<6f", 0, 0, 0, 0, 0.1, 0)),
    ):
        blob.extend(bytes(-len(blob) % 4))
        doc["accessors"].append(dict(bufferView=len(doc["bufferViews"]), type=kind, componentType=component,
                                     count=count))
        doc["bufferViews"].append(dict(buffer=0, byteOffset=len(blob), byteLength=len(data)))
        blob.extend(data)
    doc["accessors"][0].update(min=[0, 0, 0], max=[1, 1, 0])
    doc["accessors"][2]["normalized"] = True
    doc["accessors"][4].update(min=[0], max=[1])
    doc["buffers"] = [{"byteLength": len(blob)}]
    return doc, blob


def glb(doc, blob):
    text = json.dumps(doc).encode()
    text += b" " * (-len(text) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, 28 + len(text) + len(blob), len(text), b"JSON")
            + text + struct.pack("<I4s", len(blob), b"BIN\0") + blob)


class ModelTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.temp = Path(tmp.name).resolve()
        self.project = self.temp / "project"
        for name in ("models", "scenes", "scripts"):
            (self.project / name).mkdir(parents=True)
        self.path = self.project / HERO
        self.doc, self.blob = fixture()
        self.path.write_bytes(glb(self.doc, self.blob))
        (self.project / rev.MANIFEST).write_text(rev.dump(dict(name="LocalModel", entry_scene=rev.SCENE)))
        (self.project / rev.MAIN).write_text("-- test\n")
        self.scene(ENTITY)
        self.specs = [dict(kind="model", path=HERO, **models.inspect_glb(self.path))]

    def scene(self, *entities):
        (self.project / rev.SCENE).write_text(rev.dump({"entities": entities, "comment": HERO, "editor": ENTITY}))

    def inspect(self, rig=True):
        self.path.write_bytes(glb(self.doc, self.blob))
        return models.inspect_glb(self.path, require_rig=rig)

    def test_actual_clips_and_fallback_names(self):
        self.assertEqual(self.inspect(), dict(rigged=True, animations=["Armature|mixamo.com|Layer0"]))
        self.doc["animations"][0].pop("name")
        self.doc["animations"][0]["channels"][0]["target"]["node"] = 1  # joint parent
        self.assertEqual(json.loads(json.dumps(self.inspect()))["animations"], ["animation_0"])
        self.doc.pop("animations")
        self.assertEqual(self.inspect(False), dict(rigged=True, animations=[]))
        with self.assertRaisesRegex(ValueError, "Bake.*clip"):
            self.inspect()
        self.doc["nodes"][0].pop("skin")
        self.assertEqual(self.inspect(False), dict(rigged=False, animations=[]))
        with self.assertRaisesRegex(ValueError, "rigging"):
            self.inspect()

    def test_static_unindexed_triangle(self):
        self.doc["meshes"][0]["primitives"] = [{"attributes": {"POSITION": 0}}]
        self.doc["nodes"][0].pop("skin")
        for key in ("animations", "skins", "scene", "scenes"):
            self.doc.pop(key)
        self.assertEqual(self.inspect(False), {"rigged": False, "animations": []})

    def test_not_a_self_contained_glb(self):
        raw = self.path.read_bytes()
        for data in (b"{}", raw[:-1], b"gltf" + raw[4:], raw[:4] + struct.pack("<I", 1) + raw[8:],
                     raw.replace(b"JSON", b"BIN\0"), raw.replace(b"BIN\0", b"JSON")):
            self.path.write_bytes(data)
            with self.assertRaises(ValueError):
                models.inspect_glb(self.path)
        with self.path.open("wb") as f:
            f.truncate(64 * 1024**2 + 1)
        with self.assertRaisesRegex(ValueError, "64 MiB"):
            models.inspect_glb(self.path)
        self.path.unlink()
        self.path.symlink_to(self.project / rev.SCENE)
        with self.assertRaisesRegex(ValueError, "regular"):
            models.inspect_glb(self.path)

    def test_missing_external_or_invalid_data(self):
        for edit in (
            lambda d: d["asset"].update(version="1.0"),
            lambda d: d["buffers"][0].update(uri="mesh.bin"),
            lambda d: d.update(images=[{"uri": "https://example.invalid/texture.png"}]),
            lambda d: d.update(images=[{"uri": "../texture.png"}]),
            lambda d: d.update(textures=[{"source": 0}]),
            lambda d: d["buffers"][0].update(byteLength=1),
            lambda d: d["bufferViews"][0].update(byteOffset=500),
            lambda d: d["accessors"][0].update(count=1000),
            lambda d: d["accessors"][0].update(bufferView=-1),
            lambda d: d["meshes"][0]["primitives"][0].update(mode=1),
            lambda d: d["meshes"][0]["primitives"][0].update(material=0),
            lambda d: d["meshes"][0]["primitives"][0]["attributes"].pop("POSITION"),
            lambda d: d["scenes"][0].update(nodes=[1]),
            lambda d: d["nodes"][2].update(children=[1]),
            lambda d: d["nodes"][0].update(mesh=True),
        ):
            self.doc, self.blob = fixture()
            edit(self.doc)
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                self.inspect(False)

    def test_binary_data_is_checked(self):
        for stream, data in ((0, bytes(36)), (0, struct.pack("<f", float("nan"))), (1, b"\x02"),
                             (2, bytes(12)), (3, b"\x04"), (4, bytes(8)), (5, bytes(24)),
                             (5, struct.pack("<f", float("inf")))):
            self.doc, self.blob = fixture()
            start = self.doc["bufferViews"][stream]["byteOffset"]
            self.blob[start:start + len(data)] = data
            with self.subTest(stream=stream), self.assertRaises(ValueError):
                self.inspect()

    def test_unusable_rig_or_animation(self):
        for edit in (
            lambda d: d["nodes"][0].pop("skin"),
            lambda d: d["skins"][0].update(joints=[]),
            lambda d: d["skins"][0].update(skeleton=99),
            lambda d: d["meshes"][0]["primitives"][0]["attributes"].pop("WEIGHTS_0"),
            lambda d: d.update(animations=[{"name": "Walk"}]),
            lambda d: d["animations"][0]["channels"][0]["target"].update(node=0),
            lambda d: d["animations"][0]["channels"][0]["target"].update(path="weights"),
            lambda d: d["animations"][0]["samplers"][0].update(interpolation="CUBICSPLINE"),
            lambda d: d["animations"][0]["samplers"][0].update(output=88),
        ):
            self.doc, self.blob = fixture()
            edit(self.doc)
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                self.inspect()

    def test_supported_scene_bindings(self):
        models.check_scene(self.project, [])
        for fields in ({"mesh": {"model": HERO}}, {"model": HERO}, {"components": {"mesh": {"model": HERO}}}):
            self.scene({"name": "Hero", **fields})
            models.check_scene(self.project, self.specs)
        other = "models/Tree.glb"
        shutil.copyfile(self.path, self.project / other)
        self.specs.append(dict(kind="model", path=other))
        with self.assertRaisesRegex(ValueError, other):
            models.check_scene(self.project, self.specs)
        self.scene(ENTITY, {"name": "Tree", "model": other})
        models.check_scene(self.project, self.specs)
        self.path.unlink()
        with self.assertRaisesRegex(ValueError, "Missing generated GLB"):
            models.check_scene(self.project, self.specs)

    def test_only_effective_entry_scene_mesh_counts(self):
        shutil.copyfile(self.project / rev.SCENE, self.project / "scenes/other.scene.json")
        for fields in ({"texture": HERO}, {"mesh": HERO}, {"mesh": {"fallback_model": HERO}},
                       {"mesh": "box", "model": HERO}, {"mesh": {}, "components": {"mesh": {"model": HERO}}},
                       {"model": "wrong.glb", "components": {"mesh": {"model": HERO}}},
                       {"mesh": {"model": HERO, "visible": False}},
                       {"model": HERO, "transform": {"scale": [0]}}, {"model": HERO, "name": ""}):
            self.scene({"name": "Hero", **fields})
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError, 'entities: .*"model": "models/'):
                models.check_scene(self.project, self.specs)
        self.scene(ENTITY, {"name": "Hero"})
        with self.assertRaisesRegex(ValueError, "uniquely"):
            models.check_scene(self.project, self.specs)

    def test_camera_selection_counts_unnamed_cameras_like_the_player(self):
        self.doc["nodes"][0].pop("skin")
        self.doc.pop("animations")
        self.doc["meshes"][0]["primitives"][0]["attributes"] = {"POSITION": 0}
        self.path.write_bytes(glb(self.doc, self.blob))
        specs = [dict(kind="model", path=HERO, **models.inspect_glb(self.path, include_geometry=True))]
        camera = dict(components=dict(camera={}), transform=dict(position=[0, 0, -10]))
        self.scene(ENTITY, camera)
        with self.assertRaisesRegex(ValueError, "frustum"):
            models.check_scene(self.project, specs)
        self.scene(ENTITY, camera, dict(camera, name="Other"))
        models.check_scene(self.project, specs)  # Multiple active views are intentionally ambiguous.
        self.scene(ENTITY, camera, dict(camera, name="Other", components=dict(camera=dict(active=False))))
        with self.assertRaisesRegex(ValueError, "frustum"):
            models.check_scene(self.project, specs)

    def test_review_apply_undo(self):
        for path in ("models/sub/hero.glb", "models/.hero.glb", "models/-hero.glb", "models/中文.glb",
                     "models/" + "a" * 49 + ".glb", "models/hero.gltf", "models/../hero.glb", "Hero.glb"):
            self.assertFalse(rev.allowed_change(path), path)
        work = self.temp / "review"
        stage = work / "project"
        base = rev.checkout(self.project, stage)
        old = self.path.read_bytes()
        self.doc["animations"][0]["name"] = "New"
        new = glb(self.doc, self.blob)
        (stage / HERO).write_bytes(new)
        (stage / "models/Extra.glb").write_bytes(old)
        review = rev.review(self.project, work, base, False, "Models")
        self.assertCountEqual(review["files"], [HERO, "models/Extra.glb"])
        self.assertEqual(review["diff"], "")
        rev.apply(self.project, work)
        self.assertEqual(self.path.read_bytes(), new)
        rev.undo(self.project)
        self.assertEqual(self.path.read_bytes(), old)
        self.assertFalse((self.project / "models/Extra.glb").exists())

    def test_new_draft_also_requires_strict_model_paths(self):
        dest = self.temp / "new"
        nested = self.project / "models/nested/invalid.glb"
        nested.parent.mkdir()
        self.path.rename(nested)
        with self.assertRaisesRegex(ValueError, "models/name.glb"):
            rev.review(dest, self.temp, {}, True, "Models")
        nested.rename(self.path)
        rev.review(dest, self.temp, {}, True, "Models")
        rev.apply(dest, self.temp)
        self.assertEqual((dest / HERO).read_bytes(), self.path.read_bytes())

    @unittest.skipUnless(BACKEND and PLAYER.is_file(), "requires an existing Player and GENESIS_STUDIO_TEST_BACKEND")
    def test_isolated_project_and_package_playback(self):
        # Non-centred triangle: turning +X towards +Z and flipping Y should
        # still place its bottom centre at the authored point [2,3,4].
        self.doc["nodes"][0].pop("skin")
        self.doc["meshes"][0]["primitives"][0]["attributes"] = {"POSITION": 0}
        self.doc.pop("animations")
        (self.project / "models/Pivot.glb").write_bytes(glb(self.doc, self.blob))
        pivot = dict(name="Pivot", mesh=dict(model="models/Pivot.glb", auto_normalize_size=2),
                     transform=dict(position=[2, 3, 4], euler=[0, -90, 0], scale=[1, -1, 1]))
        shutil.copyfile(ROOT / "assets/models/genesis_humanoid.glb", self.path)
        info = models.inspect_glb(self.path, require_rig=True)
        self.assertEqual(info["animations"], ["Idle", "Walk", "Run", "Wave", "Death"])
        self.scene(ENTITY, pivot, dict(name="Probe", script=rev.MAIN))
        models.check_scene(self.project, [dict(kind="model", path=HERO, **info)])
        (self.project / rev.MAIN).write_text("""
__GENESIS_PLAYTEST__ = {snapshot = function()
    local hero = world:find("Hero")
    local ap = hero:get("AnimationPlayer")
    local p = world:find("Pivot"):get("Transform").position
    return {importer=hero:get("Mesh").importer, joints=hero:get("Skeleton").joint_count,
            clip=ap.current_clip, playing=ap.playing, time=ap.time, x=p.x, y=p.y, z=p.z}
end}
function tick(dt, id)
    if input:keyPressed("space") then world:find("Hero"):get("AnimationPlayer").current_clip = "Walk" end
end
""")
        (self.project / "package.json").write_text(rev.dump(dict(name="LocalModel", scene=rev.SCENE)))
        for name in ("materials/default.json", "config/game.json"):
            path = self.project / name
            path.parent.mkdir()
            path.write_text("{}")
        for rel in ("scene/pbr_mesh.vert", "generated/scene_pbr_mesh_vert.spv",
                    "generated/scene_pbr_mesh_vert.metal"):
            path = self.project / "shaders" / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / "src/genesis/renderer/shaders" / rel, path)
        (self.project / "textures").mkdir()
        shutil.copyfile(ROOT / "assets/textures/checker_albedo.png", self.project / "textures/checker.png")
        package = self.temp / "standalone/game.gpkg"
        with contextlib.redirect_stdout(io.StringIO()):
            genesis_pack.build(self.project, package, level=1)
        self.assertIn(HERO, [e[0] for e in genesis_pack.read_package(package)[1]])

        def play(cwd, **target):
            requests = [dict(op="open", backend=BACKEND, width=320, height=180, headless=True, **target),
                        dict(op="act", actions=[dict(type="wait", frames=3)]), dict(op="inspect"),
                        dict(op="act", actions=[dict(type="press", key="space", frames=2)]), dict(op="inspect"),
                        dict(op="close")]
            result = subprocess.run([PLAYER, "--backend", BACKEND, "--playtest-ipc"], cwd=cwd,
                                    env={**os.environ, "HOME": str(cwd), "TMPDIR": str(cwd)},
                                    input="".join(json.dumps(r) + "\n" for r in requests),
                                    text=True, capture_output=True, timeout=60)
            log = result.stdout + result.stderr
            self.assertEqual(result.returncode, 0, log)
            replies = [json.loads(line) for line in result.stdout.splitlines() if line.startswith("{")]
            self.assertEqual(len(replies), len(requests), log)
            self.assertTrue(all(r["ok"] and not r.get("script_errors") for r in replies), log)
            before, after = replies[0].get("snapshot"), replies[2].get("snapshot")
            self.assertTrue(before and after, log)
            self.assertEqual(before["importer"], "glb")
            for axis, expected in zip("xyz", (2, 5, 3)):
                self.assertAlmostEqual(before[axis], expected, places=5)
            self.assertGreater(before["joints"], 0)
            self.assertEqual(before["clip"], info["animations"][0])
            self.assertTrue(before["playing"])
            self.assertGreater(after["time"], before["time"])
            self.assertEqual(replies[4]["snapshot"]["clip"], "Walk")

        play(self.project, project=str(self.project))
        self.project.rename(self.temp / "closed")
        play(package.parent, package=str(package), asset_root=str(package.parent))


if __name__ == "__main__":
    unittest.main()
