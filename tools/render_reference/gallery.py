"""Deterministic GLB fixture. Optional glTF material extensions retain core PBR fallbacks."""
from collections import defaultdict
import json
import math
import random
import struct

import numpy as np


def gallery():
    materials = []
    geometry = defaultdict(list)

    def surface(name, color, metal=0., roughness=.5, **extra):
        pbr = dict(baseColorFactor=[*color, 1.], metallicFactor=metal, roughnessFactor=roughness)
        materials.append(dict(name=name, pbrMetallicRoughness=pbr, **extra))
        return len(materials) - 1

    stone = surface("Basalt", [.038, .062, .108])
    brass = surface("Brass", [.86, .42, .135], .96, .29)
    stripe = surface("Luminous inlay", [.05, .13, .15], emissiveFactor=[.14, .72, .91])
    spark = surface("Frozen sparks", [.42, .18, .025], emissiveFactor=[1., .42, .08])
    glass = surface("Glass", [.86, .97, 1.], roughness=.08, extensions={
        "KHR_materials_transmission": {"transmissionFactor": 1.},
        "KHR_materials_ior": {"ior": 1.48}})
    velvet = surface("Velvet", [.34, .018, .065], roughness=.77, extensions={
        "KHR_materials_sheen": {"sheenColorFactor": [.92, .34, .4], "sheenRoughnessFactor": .45}})
    lacquer = surface("Lacquer", [.018, .19, .25], .6, .36, extensions={
        "KHR_materials_clearcoat": {"clearcoatFactor": 1., "clearcoatRoughnessFactor": .09}})

    def quad(mat, a, b, c, d, normals=None):
        if normals is None:
            n = np.cross(np.subtract(b, a), np.subtract(c, a))
            normals = [n / np.linalg.norm(n)] * 4
        for i in (0, 1, 2, 0, 2, 3):
            geometry[mat].append((a, b, c, d)[i] + tuple(normals[i]))

    def rectangle(mat, x, y, z, w, h):
        quad(mat, (x-w, y-h, z), (x+w, y-h, z), (x+w, y+h, z), (x-w, y+h, z))

    rectangle(stone, 0, 0, -1.4, 2.4, 1.36)
    for index, mat in enumerate([brass, glass, velvet, lacquer]):
        x = (index - 1.5) * .94
        # Recessed arches and inlays remain visible through the transmission probe.
        for r, width, trim in [(.55, .018, brass), (.49, .008, stripe)]:
            for sign in [-1, 1]:
                rectangle(trim, x*1.24+sign*r, -.39, -1., width, .75)
            for i in range(40):
                def arc(j, radius):
                    a = math.pi*j/40
                    return x*1.24 + radius*math.cos(a), .36 + radius*math.sin(a), -1.
                quad(trim, arc(i, r+width), arc(i+1, r+width), arc(i+1, r-width), arc(i, r-width))
        for sign in [-1, 1]:
            rectangle(brass, x*1.24+sign*.17, -.06, -.99, .018, .63)
        rectangle(stripe, x*1.24, -.06, -.99, .012, .70)
        for i in range(64):
            def point(j):
                a = math.tau*j/64
                return math.cos(a), math.sin(a)
            def ring(j, y, radius):
                u, v = point(j)
                return x + radius*u, y, radius*v
            for lo, hi, radius, finish in [(-.78, -.52, .42, stone), (-.52, -.48, .423, brass),
                                            (-.48, -.43, .42, stone)]:
                quad(finish, ring(i, lo, radius), ring(i, hi, radius),
                     ring(i+1, hi, radius), ring(i+1, lo, radius))
            a, b = ring(i+1, -.43, .42), ring(i, -.43, .42)
            geometry[stone].extend(v + (0, 1, 0) for v in [(x, -.43, 0), a, b])
            for j in range(32):
                normals, vertices = [], []
                for u, v in [(i, j), (i, j+1), (i+1, j+1), (i+1, j)]:
                    c, s = point(u)
                    t = math.pi*(v/32 - .5)
                    n = (c*math.cos(t), math.sin(t), s*math.cos(t))
                    normals.append(n)
                    vertices.append((x+.41*n[0], -.02+.41*n[1], .41*n[2]))
                quad(mat, *vertices, normals)
    # Identical geometry instead of three independently advancing particle clocks.
    rng = random.Random(42)
    for _ in range(160):
        t = rng.uniform(-1.8, 1.8)
        y = -.65 + .16*math.sin(t*3) + rng.gauss(0, .066)
        r = rng.uniform(.002, .009)
        rectangle(spark, t, y, .47, r, r*1.45)

    blob = bytearray()
    views, accessors, primitives = [], [], []
    for mat, rows in geometry.items():
        vertices = np.asarray(rows, dtype="<f4")
        views.append(dict(buffer=0, byteOffset=len(blob), byteLength=vertices.nbytes, byteStride=24, target=34962))
        blob.extend(vertices.tobytes())
        attrs = {}
        for name, offset in [("POSITION", 0), ("NORMAL", 12)]:
            attrs[name] = len(accessors)
            acc = dict(bufferView=len(views)-1, byteOffset=offset, componentType=5126, count=len(rows), type="VEC3")
            if not offset:
                acc.update(min=vertices[:, :3].min(axis=0).tolist(), max=vertices[:, :3].max(axis=0).tolist())
            accessors.append(acc)
        primitives.append(dict(attributes=attrs, material=mat))
    doc = dict(asset=dict(version="2.0"), scene=0, scenes=[dict(nodes=[0])], nodes=[dict(mesh=0)],
               meshes=[dict(primitives=primitives)], materials=materials, accessors=accessors, bufferViews=views,
               buffers=[dict(byteLength=len(blob))],
               extensionsUsed=[key for m in materials for key in m.get("extensions", {})])
    encoded = json.dumps(doc, separators=(",", ":")).encode()
    encoded += b" " * (-len(encoded) % 4)
    return (struct.pack("<4sIII4s", b"glTF", 2, 28+len(encoded)+len(blob), len(encoded), b"JSON") + encoded
            + struct.pack("<I4s", len(blob), b"BIN\0") + blob)
