"""Offline tests for Studio's optional GLB measurements; no user assets required."""
import math
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

import studio_asset_jobs as jobs
import studio_models as models
from test_studio_models import glb


# Upright rear panel at -X, lower end at +X, joined by a base.
POINTS = [(-2, 0, -1), (-2, 0, 1), (-2, 4, -1), (-2, 4, 1),
          (2, 0, -1), (2, 0, 1), (2, 1.5, -1), (2, 1.5, 1)]
INDICES = [0, 1, 2, 2, 1, 3, 4, 6, 5, 5, 6, 7, 0, 4, 1, 1, 4, 5]


class GeometryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "arbitrary.glb"
        self.build()

    def stream(self, kind, component, count, data, stride=None, offset=0):
        index = len(self.doc["accessors"])
        view = dict(buffer=0, byteOffset=len(self.blob), byteLength=len(data))
        if stride:
            view["byteStride"] = stride
        self.doc["bufferViews"].append(view)
        self.doc["accessors"].append(dict(bufferView=index, byteOffset=offset, count=count,
                                          componentType=component, type=kind))
        self.blob.extend(data)
        self.blob.extend(bytes(-len(data) % 4))
        return index

    def build(self, points=POINTS, indices=INDICES, mode=4):
        self.blob = bytearray()
        self.prim = dict(attributes={"POSITION": 0}, mode=mode)
        self.doc = dict(asset={"version": "2.0"}, nodes=[{"mesh": 0}], accessors=[], bufferViews=[],
                        meshes=[dict(primitives=[self.prim])])
        data = b"".join(struct.pack("<4f", 999, *p) for p in points)
        self.stream("VEC3", 5126, len(points), data, stride=16, offset=4)
        # Neither the advertised bounds nor interleaved data are geometry.
        self.doc["accessors"][0].update(min=[-100] * 3, max=[100] * 3)
        if indices is not None:
            self.prim["indices"] = self.stream("SCALAR", 5121, len(indices), bytes(indices))

    def inspect(self, **kwargs):
        self.doc["buffers"] = [{"byteLength": len(self.blob)}]
        self.path.write_bytes(glb(self.doc, self.blob))
        return models.inspect_glb(self.path, include_geometry=True, **kwargs)

    def test_opt_in_and_publication(self):
        result = self.inspect()
        self.assertEqual(models.inspect_glb(self.path), {"rigged": False, "animations": []})
        geometry = result["geometry"]
        self.assertEqual(geometry["min"], [-2, 0, -1])
        self.assertEqual(geometry["max"], [2, 4, 1])
        self.assertEqual(geometry["front_hint"], "+X")
        dest = self.path.parent / "models" / "other.glb"
        self.assertEqual(jobs._publish_model(self.path, dest, False),
                         dict(kind="model", path="models/other.glb", **result))

    def test_active_scene_parent_trs_child_matrix(self):
        q = math.sqrt(0.5)
        self.doc.update(scene=1, scenes=[{"nodes": [2]}, {"nodes": [1]}], nodes=[
            dict(mesh=0, matrix=[-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 2, -1, 4, 1]),
            dict(children=[0], translation=[10, 20, 30], scale=[2, 3, 1], rotation=[0, q, 0, q]),
            dict(mesh=0, translation=[100, 200, 300]),
        ])
        geometry = self.inspect()["geometry"]
        for actual, expected in zip(geometry["min"] + geometry["max"], [13, 17, 22, 15, 29, 30]):
            self.assertAlmostEqual(actual, expected)
        self.assertEqual(geometry["front_hint"], "+Z")

    def test_rotated_and_diagonal(self):
        for degrees, expected in ((90, "-Z"), (180, "-X"), (45, "unknown")):
            a = math.radians(degrees) / 2
            self.doc["nodes"][0]["rotation"] = [0, math.sin(a), 0, math.cos(a)]
            with self.subTest(degrees=degrees):
                self.assertEqual(self.inspect()["geometry"]["front_hint"], expected)

    def test_all_instances_but_no_collapsed_triangles(self):
        self.doc["nodes"].extend([dict(mesh=0, scale=[-1, 1, 1], translation=[4, 0, 0]),
                                  dict(mesh=0, scale=[0, 0, 0], translation=[80, 90, 100])])
        geometry = self.inspect()["geometry"]
        self.assertEqual(geometry["min"], [-2, 0, -1])
        self.assertEqual(geometry["max"], [6, 4, 1])
        self.assertEqual(geometry["front_hint"], "unknown")

    def test_unused_vertices_lines_and_collinear_triangles_do_not_count(self):
        self.build(POINTS + [(50, 50, 50), (60, 60, 60), (70, 70, 70), (-100, 0, 0)],
                   INDICES + [8, 9, 10])
        self.doc["meshes"][0]["primitives"].append(dict(mode=1, attributes={"POSITION": 0}))
        geometry = self.inspect()["geometry"]
        self.assertEqual(geometry["min"], [-2, 0, -1])
        self.assertEqual(geometry["max"], [2, 4, 1])
        self.assertEqual(geometry["front_hint"], "+X")

    def test_strip_and_unindexed_fan(self):
        points = [(0, 0, 0), (1, 0, 0), (0, 1, 0), (3, 2, 0)]
        self.build(points + [(99, 0, 0)], [0, 1, 2, 3, 3, 4], 5)
        self.assertEqual(self.inspect()["geometry"]["max"], [3, 2, 0])
        # The final three points are collinear; only a fan anchored at 0 reaches the last point.
        self.build(points[:3] + [(-1, 2, 0)], None, 6)
        geometry = self.inspect()["geometry"]
        self.assertEqual(geometry["min"], [-1, 0, 0])
        self.assertEqual(geometry["max"], [1, 2, 0])
        self.assertEqual(geometry["front_hint"], "unknown")

    def test_no_guess_for_equal_or_similar_ends_or_narrow_spikes(self):
        for height, width in ((4, 1), (3, 1), (1.5, 0.1)):
            self.build([(x, height if x > 0 and y else y, z * width if y == 4 else z)
                        for x, y, z in POINTS])
            with self.subTest(height=height, width=width):
                self.assertEqual(self.inspect()["geometry"]["front_hint"], "unknown")

    def test_no_guess_for_an_animated_or_skinned_prop(self):
        times = self.stream("SCALAR", 5126, 2, struct.pack("<2f", 0, 1))
        moves = self.stream("VEC3", 5126, 2, struct.pack("<6f", 0, 0, 0, 1, 0, 0))
        target = dict(node=0, path="translation")
        self.doc["animations"] = [dict(name="Slide", samplers=[dict(input=times, output=moves)],
                                       channels=[dict(sampler=0, target=target)])]
        self.assertEqual(self.inspect()["geometry"]["front_hint"], "unknown")
        self.doc["nodes"][0]["skin"] = 0
        self.doc["nodes"].append({})
        self.doc["skins"] = [dict(joints=[1])]
        n = len(POINTS)
        self.prim["attributes"].update(JOINTS_0=self.stream("VEC4", 5121, n, bytes(n * 4)),
                                       WEIGHTS_0=self.stream("VEC4", 5121, n, bytes([255, 0, 0, 0] * n)))
        self.doc["accessors"][-1]["normalized"] = True
        target["node"] = 1
        result = self.inspect(require_rig=True)
        self.assertEqual(result["animations"], ["Slide"])
        self.assertTrue(result["rigged"])
        self.assertEqual(result["geometry"]["front_hint"], "unknown")
        del self.doc["animations"]
        self.assertEqual(self.inspect()["geometry"]["front_hint"], "unknown")

    def test_measurement_rejects_invalid_transforms_and_bounds(self):
        for fields in (dict(scale=[1, True, 1]), dict(rotation=[0] * 4), dict(matrix=[1] * 16),
                       dict(translation=[1, 2]), dict(scale=[0, 0, 0]), dict(scale=[2e38, 1, 1])):
            self.doc["nodes"] = [dict(mesh=0, **fields)]
            with self.subTest(fields=fields), self.assertRaises(ValueError):
                self.inspect()

    def test_measurement_budget_includes_repeated_instances(self):
        with patch.object(models, "_MAX_GEOMETRY_SAMPLES", len(POINTS) + len(INDICES)):
            self.inspect()
            self.doc["nodes"].append(dict(mesh=0))
            with self.assertRaisesRegex(ValueError, "simplify"):
                self.inspect()
            self.assertEqual(models.inspect_glb(self.path), {"rigged": False, "animations": []})


if __name__ == "__main__":
    unittest.main()
