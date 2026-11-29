#!/usr/bin/env python3
"""Generate Genesis' original skinned humanoid and five glTF animation clips.

The asset deliberately uses only the Python standard library.  Geometry is in
model-space bind pose, has four joint influences per vertex, and the same GLB
can be instantiated with independent animation poses by the engine.
"""
import json
import math
import os
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "assets", "models", "genesis_humanoid.glb")

BONES = [
    ("Root", -1, (0, 0, 0)),
    ("Pelvis", 0, (0, 1.0, 0)),
    ("Spine", 1, (0, 0.38, 0)),
    ("Head", 2, (0, 0.55, 0)),
    ("UpperArm.L", 2, (-0.36, 0.30, 0)),
    ("LowerArm.L", 4, (-0.40, 0, 0)),
    ("Hand.L", 5, (-0.34, 0, 0)),
    ("UpperArm.R", 2, (0.36, 0.30, 0)),
    ("LowerArm.R", 7, (0.40, 0, 0)),
    ("Hand.R", 8, (0.34, 0, 0)),
    ("UpperLeg.L", 1, (-0.18, -0.04, 0)),
    ("LowerLeg.L", 10, (0, -0.46, 0)),
    ("Foot.L", 11, (0, -0.44, 0.10)),
    ("UpperLeg.R", 1, (0.18, -0.04, 0)),
    ("LowerLeg.R", 13, (0, -0.46, 0)),
    ("Foot.R", 14, (0, -0.44, 0.10)),
]

verts, normals, joints, weights, indices = [], [], [], [], []


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def mul(a, s):
    return tuple(x * s for x in a)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def normalize(a):
    length = math.sqrt(sum(x * x for x in a)) or 1.0
    return tuple(x / length for x in a)


def vertex(p, n, influences):
    verts.append(p)
    normals.append(normalize(n))
    pairs = list(influences)[:4]
    total = sum(w for _, w in pairs) or 1.0
    pairs = [(j, w / total) for j, w in pairs]
    pairs += [(0, 0.0)] * (4 - len(pairs))
    joints.append(tuple(j for j, _ in pairs))
    weights.append(tuple(w for _, w in pairs))
    return len(verts) - 1


def box(center, size, bone):
    start = len(verts)
    hx, hy, hz = (v * 0.5 for v in size)
    faces = [
        ((1, 0, 0), [(hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz), (hx, -hy, hz)]),
        ((-1, 0, 0), [(-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz), (-hx, -hy, -hz)]),
        ((0, 1, 0), [(-hx, hy, -hz), (-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz)]),
        ((0, -1, 0), [(-hx, -hy, hz), (-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz)]),
        ((0, 0, 1), [(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)]),
        ((0, 0, -1), [(hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz)]),
    ]
    for n, corners in faces:
        base = len(verts)
        for p in corners:
            vertex(add(center, p), n, [(bone, 1.0)])
        indices.extend((base, base + 1, base + 2, base, base + 2, base + 3))
    assert len(verts) > start


def segment(a, b, radius, bone_a, bone_b, sides=8):
    base = len(verts)
    axis = normalize(sub(b, a))
    helper = (0, 0, 1) if abs(axis[2]) < 0.9 else (1, 0, 0)
    u = normalize(cross(axis, helper))
    v = normalize(cross(axis, u))
    for ring, t in enumerate((0.0, 0.5, 1.0)):
        center = add(a, mul(sub(b, a), t))
        w0, w1 = (1.0, 0.0) if ring == 0 else ((0.5, 0.5) if ring == 1 else (0.0, 1.0))
        for side in range(sides):
            angle = 2 * math.pi * side / sides
            radial = add(mul(u, math.cos(angle)), mul(v, math.sin(angle)))
            vertex(add(center, mul(radial, radius)), radial, [(bone_a, w0), (bone_b, w1)])
    for ring in range(2):
        for side in range(sides):
            a0 = base + ring * sides + side
            a1 = base + ring * sides + (side + 1) % sides
            b0, b1 = a0 + sides, a1 + sides
            indices.extend((a0, b1, b0, a0, a1, b1))


def quat(axis, angle):
    s = math.sin(angle * 0.5)
    return (axis[0] * s, axis[1] * s, axis[2] * s, math.cos(angle * 0.5))


def mul_quat(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def mat_inverse_rigid_bind(global_positions):
    result = []
    for p in global_positions:
        # Bind rotations are identity, so inverse bind is translation(-p).
        result.extend((1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -p[0], -p[1], -p[2], 1))
    return result


def build_geometry():
    global_positions = []
    for name, parent, offset in BONES:
        global_positions.append(offset if parent < 0 else add(global_positions[parent], offset))
    p = global_positions
    box(add(p[1], (0, 0.10, 0)), (0.46, 0.34, 0.30), 1)
    box(add(p[2], (0, 0.12, 0)), (0.58, 0.58, 0.34), 2)
    box(add(p[3], (0, 0.16, 0)), (0.34, 0.36, 0.34), 3)
    for upper, lower, hand in ((4, 5, 6), (7, 8, 9)):
        segment(p[upper], p[lower], 0.105, upper, lower)
        segment(p[lower], p[hand], 0.085, lower, hand)
        box(add(p[hand], ((0.04 if hand == 6 else -0.04), 0, 0)), (0.16, 0.12, 0.16), hand)
    for upper, lower, foot in ((10, 11, 12), (13, 14, 15)):
        segment(p[upper], p[lower], 0.14, upper, lower)
        segment(p[lower], p[foot], 0.115, lower, foot)
        box(add(p[foot], (0, 0.01, 0.10)), (0.24, 0.15, 0.40), foot)
    return p


GLOBAL = build_geometry()
blob = bytearray()
buffer_views = []
accessors = []


def accessor(values, kind, component=5126, target=None, minmax=False):
    while len(blob) % 4:
        blob.append(0)
    offset = len(blob)
    widths = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}
    width = widths[kind]
    flat = []
    for value in values:
        if isinstance(value, (tuple, list)):
            flat.extend(value)
        else:
            flat.append(value)
    if component == 5126:
        blob.extend(struct.pack("<%sf" % len(flat), *flat))
    elif component == 5123:
        blob.extend(struct.pack("<%sH" % len(flat), *flat))
    else:
        raise ValueError(component)
    view = {"buffer": 0, "byteOffset": offset, "byteLength": len(blob) - offset}
    if target is not None:
        view["target"] = target
    view_index = len(buffer_views)
    buffer_views.append(view)
    entry = {"bufferView": view_index, "componentType": component, "count": len(values), "type": kind}
    if minmax:
        entry["min"] = [min(v[i] for v in values) for i in range(width)]
        entry["max"] = [max(v[i] for v in values) for i in range(width)]
    accessors.append(entry)
    return len(accessors) - 1


def animation(name, duration, tracks, loop=True):
    channels, samplers = [], []
    for node, path, samples in tracks:
        times = [duration * t for t, _ in samples]
        values = [value for _, value in samples]
        sampler = {"input": accessor(times, "SCALAR"), "output": accessor(values, "VEC3" if path == "translation" else "VEC4"), "interpolation": "LINEAR"}
        channels.append({"sampler": len(samplers), "target": {"node": node, "path": path}})
        samplers.append(sampler)
    return {"name": name, "channels": channels, "samplers": samplers, "extras": {"loop": loop}}


def sine_track(node, axis, amplitude, phase=0.0, samples=9):
    return node, "rotation", [(i / (samples - 1), quat(axis, amplitude * math.sin(phase + 2 * math.pi * i / (samples - 1)))) for i in range(samples)]


def make_asset():
    pos_acc = accessor(verts, "VEC3", target=34962, minmax=True)
    nrm_acc = accessor(normals, "VEC3", target=34962)
    jnt_acc = accessor(joints, "VEC4", component=5123, target=34962)
    wgt_acc = accessor(weights, "VEC4", target=34962)
    idx_acc = accessor(indices, "SCALAR", component=5123, target=34963)
    ibm = mat_inverse_rigid_bind(GLOBAL)
    ibm_acc = accessor([tuple(ibm[i:i + 16]) for i in range(0, len(ibm), 16)], "MAT4")

    nodes = []
    for i, (name, parent, offset) in enumerate(BONES):
        node = {"name": name, "translation": list(offset)}
        children = [j for j, (_, p, _) in enumerate(BONES) if p == i]
        if children:
            node["children"] = children
        nodes.append(node)
    mesh_node = len(nodes)
    nodes.append({"name": "CharacterMesh", "mesh": 0, "skin": 0})

    animations = []
    animations.append(animation("Idle", 2.0, [
        sine_track(2, (0, 0, 1), 0.035),
        sine_track(4, (1, 0, 0), 0.045),
        sine_track(7, (1, 0, 0), -0.045),
        (1, "translation", [(0, (0, 1.0, 0)), (0.5, (0, 1.025, 0)), (1, (0, 1.0, 0))]),
    ]))
    walk = [sine_track(10, (1, 0, 0), 0.55), sine_track(13, (1, 0, 0), -0.55),
            sine_track(4, (1, 0, 0), -0.45), sine_track(7, (1, 0, 0), 0.45),
            sine_track(11, (1, 0, 0), 0.38, math.pi / 2), sine_track(14, (1, 0, 0), 0.38, -math.pi / 2),
            (1, "translation", [(0, (0, 1, 0)), (0.25, (0, 1.035, 0)), (0.5, (0, 1, 0)), (0.75, (0, 1.035, 0)), (1, (0, 1, 0))])]
    animations.append(animation("Walk", 1.0, walk))
    run = [sine_track(10, (1, 0, 0), 0.85), sine_track(13, (1, 0, 0), -0.85),
           sine_track(4, (1, 0, 0), -0.75), sine_track(7, (1, 0, 0), 0.75),
           sine_track(11, (1, 0, 0), 0.7, math.pi / 2), sine_track(14, (1, 0, 0), 0.7, -math.pi / 2),
           (0, "translation", [(0, (0, 0, 0)), (1, (0, 0, -1.5))])]
    animations.append(animation("Run", 0.75, run))
    wave = [sine_track(8, (0, 0, 1), 0.65, samples=9),
            (7, "rotation", [(0, quat((0, 0, 1), -1.8)), (1, quat((0, 0, 1), -1.8))]),
            (2, "rotation", [(0, quat((0, 1, 0), 0)), (0.5, quat((0, 1, 0), -0.16)), (1, quat((0, 1, 0), 0))])]
    animations.append(animation("Wave", 2.0, wave))
    death = [(1, "rotation", [(0, quat((0, 0, 1), 0)), (0.65, quat((0, 0, 1), 1.15)), (1, quat((0, 0, 1), 1.45))]),
             (1, "translation", [(0, (0, 1, 0)), (0.65, (0, 0.45, 0)), (1, (0, 0.18, 0))])]
    animations.append(animation("Death", 1.2, death, loop=False))

    document = {
        "asset": {"version": "2.0", "generator": "Genesis Render gen_skeletal_asset.py", "copyright": "Original procedural Genesis demo asset"},
        "scene": 0,
        "scenes": [{"name": "GenesisHumanoid", "nodes": [0, mesh_node]}],
        "nodes": nodes,
        "meshes": [{"name": "WeightedHumanoid", "primitives": [{"attributes": {"POSITION": pos_acc, "NORMAL": nrm_acc, "JOINTS_0": jnt_acc, "WEIGHTS_0": wgt_acc}, "indices": idx_acc, "material": 0}]}],
        "skins": [{"name": "HumanoidSkin", "joints": list(range(len(BONES))), "inverseBindMatrices": ibm_acc, "skeleton": 0}],
        "animations": animations,
        "materials": [{"name": "HumanoidBlue", "pbrMetallicRoughness": {"baseColorFactor": [0.12, 0.55, 0.86, 1], "metallicFactor": 0.18, "roughnessFactor": 0.48}}],
        "buffers": [{"byteLength": len(blob)}],
        "bufferViews": buffer_views,
        "accessors": accessors,
    }
    json_data = json.dumps(document, separators=(",", ":")).encode("utf-8")
    json_data += b" " * ((-len(json_data)) % 4)
    binary = bytes(blob) + b"\0" * ((-len(blob)) % 4)
    total = 12 + 8 + len(json_data) + 8 + len(binary)
    with open(OUT, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(json_data), 0x4E4F534A))
        f.write(json_data)
        f.write(struct.pack("<II", len(binary), 0x004E4942))
        f.write(binary)
    print("wrote %s: %d vertices, %d triangles, %d joints, %d clips" % (OUT, len(verts), len(indices) // 3, len(BONES), len(animations)))


if __name__ == "__main__":
    make_asset()
