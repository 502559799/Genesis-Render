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
        for fields in ({}, dict(transform=dict(PROP["transform"], euler=[0, 270, 0])),
                       dict(mesh=dict(MESH, auto_normalize_size=2), transform=dict(PROP["transform"], scale=[2]))):
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError, "redundant"):
                self.check(PROP, dict(PROP, name="Duplicate", **fields))

    def test_anchor_requires_a_separate_translating_pivot_and_oriented_bounds(self):
        for fields in (dict(mesh="box"), dict(components=dict(mesh="box")), dict(parent="Other"),
                       dict(transform=dict(euler=[0, 45, 0])), dict(transform=dict(scale=[0]))):
            pivot = dict(PIVOT, **fields)
            with self.subTest(fields=fields), self.assertRaisesRegex(ValueError, "root pivot"):
                check_layout({"Target": pivot, "Panel": PROP}, [(PROP, MESH)], SPEC)
        with self.assertRaisesRegex(ValueError, "root pivot"):
            self.check(dict(PROP, name="Target"))  # self-parent
        # Inside the turned prop's world AABB, but beyond its narrow local Z extent.
        turned = dict(PROP, transform=dict(position=[1.5, -2, 1.5], euler=[0, 45, 0]))
        with self.assertRaisesRegex(ValueError, "outside the mesh"):
            self.check(turned, spec=dict(SPEC, face_camera=False))

    def test_unresolved_or_decorative_copy_cannot_hide_an_invalid_instance(self):
        unresolved = dict(PROP, name="Nested", parent="Other")
        visible = dict(PROP, name="Copy", parent="", transform=dict(position=[3, 0, -2], euler=[0, -90, 0]))
        with self.assertRaisesRegex(ValueError, "outside the mesh"):
            self.check(unresolved, dict(PROP, transform=dict(position=[0, 1, 0])))
        with self.assertRaisesRegex(ValueError, "redundant"):
            self.check(unresolved, PROP, dict(PROP, name="Duplicate"))
        with self.assertRaisesRegex(ValueError, "sideways"):
            self.check(visible, dict(PROP, transform=dict(position=[0, -2, 0])))
        scenery = dict(SPEC, anchor=None, face_camera=False)
        self.check(unresolved, spec=scenery)  # no reliable world pose to test
        with self.assertRaisesRegex(ValueError, "frustum"):
            self.check(unresolved, dict(PROP, transform=dict(position=[0, 0, 50])), spec=scenery)

    def test_facing_respects_mirrors_tilt_and_parallel_orthographic_rays(self):
        mirrored = dict(PROP, transform=dict(PROP["transform"], scale=[-1, 1, 1]))
        with self.assertRaisesRegex(ValueError, r"sideways.*\[0,90"):
            self.check(mirrored)
        self.check(dict(mirrored, transform=dict(mirrored["transform"], euler=[0, 90, 0])))
        with self.assertRaisesRegex(ValueError, "sideways"):
            self.check(dict(PROP, transform=dict(PROP["transform"], euler=[1, 90, 0])))
        ortho = dict(CAMERA, transform=dict(position=[20, 2, 1]),
                     components=dict(camera=dict(orthographic=True, ortho_size=30)))
        self.check(PROP, camera=ortho)
        with self.assertRaisesRegex(ValueError, "sideways"):
            self.check(dict(PROP, transform=dict(position=[0, -2, 0])), camera=ortho)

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
        unowned = [{k: v for k, v in item.items() if k != "parts"} for item in (MODEL, other)]
        validate_assets(project, unowned[:1], **settings)  # Single-model plans remain compatible.
        for batch in (unowned, [MODEL, unowned[1]], [unowned[0], other]):
            with self.subTest(batch=batch), self.assertRaisesRegex(AssetPlanError, "every model"):
                validate_assets(project, batch, **settings)
        for fields in (dict(parts=["shell", "ring"]), dict(parts="shell"), dict(parts=[]),
                       dict(parts=["a__b"]), dict(parts=["shell_"]), dict(parts=["x" * 33]),
                       dict(parts=["shell", "shell"]), dict(face_camera=1), dict(anchor="../Target"),
                       dict(anchor="Target"), dict(anchor="Target点"), dict(anchor="a" * 49),
                       dict(prompt="  GOAL panel with a ring  ")):
            with self.subTest(fields=fields), self.assertRaises(AssetPlanError):
                validate_assets(project, [MODEL, dict(other, **fields)], **settings)
        with self.assertRaisesRegex(AssetPlanError, "static props"):
            validate_assets(project, [dict(MODEL, rig=True), other], auto_rig=True, **settings)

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
        self.assertIn("Interaction pivot: Target", result["approval"])
        self.assertIn("low/open side", result["approval"])
        self.assertTrue(case.approve(resume.DISCONNECT)["resumable"])
        case.quote.reset_mock()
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
        case.quote.assert_not_called()
        repair = json.loads(case.f.models[-1]["user"])
        for key in ("parts", "anchor", "face_camera"):
            self.assertNotIn(key, case.generated[0])
            self.assertEqual(repair["asset_specs"][0][key], MODEL[key])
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
