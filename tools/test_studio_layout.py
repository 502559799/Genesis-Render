"""Assembly checks with synthetic, non-centred 3D props. Never contact a provider."""
import json
import math
from pathlib import Path
import unittest

import studio_revision as rev
from studio_checks import AssetPlanError, validate_assets
from studio_layout import check_layout
import test_studio_asset_jobs as jobs
import test_studio_geometry as geometry
import test_studio_resume as resume


MODEL = dict(kind="model", path="models/goal.glb", prompt="Goal panel with a ring",
             parts=["panel", "ring"], face_camera=True, anchor="Target")
CAMERA = dict(name="Eye", transform=dict(position=[0, 2, 8]), components=dict(camera={}))
PIVOT = dict(name="Target", transform=dict(position=[0, 2, -2]))
MESH = dict(model=MODEL["path"], auto_normalize_size=4)
PROP = dict(name="Panel", parent="Target", mesh=MESH, transform=dict(position=[0, -2, 0], euler=[0, -90, 0]))
SPEC = dict(MODEL, geometry=dict(min=[-2, 0, -1], max=[2, 4, 1], front_hint="+X"))


class LayoutTest(unittest.TestCase):
    def check(self, *props, spec=SPEC, camera=CAMERA):
        named = {e["name"]: e for e in (PIVOT, camera, *props)}
        check_layout(named, [(p, p["mesh"]) for p in props], spec)

    def test_turn_toward_camera_and_accept_editor_quaternion(self):
        self.check(PROP)
        q = math.sqrt(.5)
        self.check(dict(PROP, transform=dict(position=[0, -2, 0], rotation=[0, -q, 0, q])))
        side = dict(PROP, transform=dict(position=[0, -2, 0]))
        for yaw in (0, 90, 180):
            with self.subTest(yaw=yaw), self.assertRaisesRegex(ValueError, r"sideways.*-90"):
                self.check(dict(PROP, transform=dict(position=[0, -2, 0], euler=[0, yaw, 0])))
        self.check(side, spec=dict(SPEC, face_camera=False))
        self.check(side, spec=dict(SPEC, geometry=dict(SPEC["geometry"], front_hint="unknown")))
        self.check(side, camera=dict(CAMERA, transform=dict(position=[8, 2, -2], euler=[0, 90, 0])))

    def test_pivot_and_duplicate_placement(self):
        with self.assertRaisesRegex(ValueError, "mount"):
            self.check(dict(PROP, parent="Unrelated"))
        with self.assertRaisesRegex(ValueError, "outside the mesh"):
            self.check(dict(PROP, transform=dict(position=[0, 1, 0])))
        with self.assertRaisesRegex(ValueError, "redundant"):
            self.check(PROP, dict(PROP, name="Duplicate"))

    def test_frustum_includes_partial_intersection_and_repeated_scenery(self):
        def prop(x, z):
            return dict(PROP, name=f"P{x}_{z}", transform=dict(position=[x, -2, z]))
        scenery = dict(SPEC, face_camera=False, anchor=None)
        for p in (prop(40, 0), prop(0, 14), prop(0, -600)):
            with self.assertRaisesRegex(ValueError, "frustum"):
                self.check(p, spec=scenery)
            self.check(p, prop(0, 0), spec=scenery)
        ortho = dict(CAMERA, components=dict(camera=dict(orthographic=True, ortho_size=4)))
        self.check(prop(5, 0), spec=scenery, camera=ortho)
        with self.assertRaisesRegex(ValueError, "frustum"):
            self.check(prop(6, 0), spec=scenery, camera=ortho)
        self.check(prop(0, 14), spec=dict(scenery, rigged=True))
        self.check(prop(0, 14), spec=scenery, camera=dict(CAMERA, components=dict(camera=dict(active=False))))

    def test_plan_rejects_overlapping_roles_and_duplicate_jobs_before_quote(self):
        other = dict(kind="model", path="models/cabinet.glb", prompt="Empty frame", parts=["shell"])
        settings = dict(external_3d=True)
        project = Path(__file__).parent
        validate_assets(project, [MODEL, other], **settings)
        with self.assertRaisesRegex(AssetPlanError, "every model"):
            validate_assets(project, [MODEL, {k: v for k, v in other.items() if k != "parts"}], **settings)
        for fields in (dict(parts=["shell", "ring"]), dict(parts="shell"), dict(parts=[]),
                       dict(parts=["shell", "shell"]), dict(face_camera=1), dict(anchor="../Target"),
                       dict(prompt="  GOAL panel with a ring  ")):
            with self.subTest(fields=fields), self.assertRaises(AssetPlanError):
                validate_assets(project, [MODEL, dict(other, **fields)], **settings)

    def test_geometry_survives_resume_and_repair_does_not_regenerate_assets(self):
        case = jobs.AssetWorkflowTest()
        case.setUp()
        self.addCleanup(case.doCleanups)
        mesh = geometry.GeometryTest()
        mesh.setUp()
        self.addCleanup(mesh.doCleanups)
        mesh.inspect()
        case.model = mesh.path
        result = case.f.worker(dict(jobs.PLAN, assets=[MODEL]))
        self.assertIn("Owns: panel, ring", result["approval"])
        self.assertTrue(case.approve(resume.DISCONNECT)["resumable"])
        checkpoint = case.f.work / "resume.json"
        old = json.loads(checkpoint.read_text())
        spec = old["draft"]["task"]["asset_specs"][0]
        self.assertEqual(spec.pop("geometry")["front_hint"], "+X")
        checkpoint.write_text(rev.dump(old))  # simulate an older checkpoint

        def answer(prop):
            return dict(summary="Mount target", actions=resume.ACTIONS, edits=[
                dict(path=rev.SCENE, content=rev.dump(dict(entities=[CAMERA, PIVOT, prop])))])

        result = case.f.worker(answer(dict(PROP, transform=dict(position=[0, -2, 0]))), answer(PROP), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(case.generated), 1)
        self.assertNotIn("parts", case.generated[0])
        repair = json.loads(case.f.models[-1]["user"])
        self.assertIn("sideways", repair["diagnostic"])
        self.assertEqual(repair["asset_specs"][0]["geometry"], SPEC["geometry"])
        self.assertEqual(len(case.f.played), 2)
        self.assertEqual(case.f.worker(op="apply")["kind"], "ready")
        scene = case.f.root / rev.SCENE
        previous = json.loads(scene.read_text())
        previous["entities"][-1]["transform"].pop("euler")
        scene.write_text(rev.dump(previous))
        offline = case.f.work / "offline"
        offline.mkdir()
        result = case.f.worker(op="verify", new=False, work=str(offline))
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn("sideways", result["quality"])
        self.assertFalse(case.f.models)
        self.assertEqual(len(case.generated), 1)
        self.assertNotIn("euler", json.loads(scene.read_text())["entities"][-1]["transform"])


if __name__ == "__main__":
    unittest.main()
