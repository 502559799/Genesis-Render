"""Offline checks for generated GLBs and their bindings in a Genesis Studio scene."""
from __future__ import annotations

from collections import Counter
import json
import math
from pathlib import Path
import struct

if __package__:
    from . import studio_revision as rev
else:
    import studio_revision as rev


MODEL_RULES = """Put every generated GLB in scenes/main.scene.json's top-level entities array, e.g.
{"name":"Hero","transform":{"position":[0,0,0]},"mesh":{"model":"models/hero.glb","auto_normalize_size":1.8,"ground_align":true}}.
Use the exact asset path and unique entity names. Each GLB owns its listed parts: do not recreate them with
another mesh. Reuse a GLB at distinct poses only. Keep at least one instance (the anchored one if specified)
in the initial 640x360 view. Use a single active components.camera, +Y up, looking down -Z at zero rotation.
geometry.min/max are measured model-space bounds, NOT scene positions. auto_normalize_size
sets the longest dimension before transform.scale and rotation. ground_align (default true with normalization)
puts the rotated bottom center at position; use false for centered moving objects. geometry.front_hint estimates
the low/open side of high-backed static props, not character facing. For face_camera:true aim that side
toward the camera. With positive scale and a camera at +Z use transform.euler [0,-90,0] for +X,
[0,90,0] for -X, [0,180,0] for -Z, [0,0,0] for +Z. Never guess from 'unknown'.
Keep the approach and flight path clear. For anchor, create a separate uniquely named root pivot with that
exact name, position only, no mesh. Set the mesh entity's top-level "parent" to that name. Offset the mesh
locally so its interaction point is at the pivot, inside the rotated and scaled model bounds.
Use the same pivot and dimensions for collisions, scoring and FX; do not hardcode a separate target in Lua.
drawLine3D thickness is in world units (try 0.02), not pixels. Leave the action unobstructed by HUD.
Omit material to keep GLB textures. The first clip autoplays;
to switch, set world:find("Hero"):get("AnimationPlayer").current_clip to an exact animations name in Lua
only on state changes. Do not invent clip names or scene animation fields."""

_LIMIT = 64 * 1024**2
_COMPONENT = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
_WIDTH = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _uint(value):
    _require(type(value) is int and value >= 0, "GLB: invalid index, count or byte offset")
    return value


def _items(doc, key):
    items = doc.get(key, [])
    _require(isinstance(items, list) and all(isinstance(x, dict) for x in items),
             f"GLB: expected an array of {key} objects")
    return items


def _object(pairs):
    obj = dict(pairs)
    _require(len(obj) == len(pairs), "GLB: duplicate JSON key")
    return obj


def _invalid_number(_):
    raise ValueError("GLB: invalid JSON number")


def _read_glb(path):
    _require(not path.is_symlink() and path.is_file(), "Expected a regular generated GLB file")
    size = path.stat().st_size
    _require(28 <= size <= _LIMIT, "Expected a GLB 2.0 file of at most 64 MiB")
    with path.open("rb") as src:
        raw = src.read(size + 1)
    _require(len(raw) == size and struct.unpack_from("<4sII", raw) == (b"glTF", 2, size),
             "Invalid GLB 2.0 header or length")
    length, tag = struct.unpack_from("<I4s", raw, 12)
    end = 20 + length
    _require(tag == b"JSON" and length % 4 == 0 and end + 8 <= size, "Invalid GLB JSON chunk")
    length, tag = struct.unpack_from("<I4s", raw, end)
    _require(tag == b"BIN\0" and length % 4 == 0 and end + 8 + length == size, "Invalid GLB BIN chunk")
    doc = json.loads(raw[20:end].decode("utf-8"), object_pairs_hook=_object, parse_constant=_invalid_number)
    _require(doc["asset"]["version"] == "2.0", "Expected glTF 2.0 metadata")
    buffers = _items(doc, "buffers")
    images = _items(doc, "images")
    # The importer does not decode data URI images. Require embedded buffer views, even for textures.
    _require(len(buffers) == 1 and not any("uri" in obj for obj in buffers + images),
             "Export a single GLB with embedded textures and no external buffers or image URIs")
    used = _uint(buffers[0]["byteLength"])
    _require(0 < used <= length <= used + 3, "GLB: embedded buffer length does not match BIN")
    views = _items(doc, "bufferViews")
    for view in views:
        offset, count = _uint(view.get("byteOffset", 0)), _uint(view["byteLength"])
        _require(_uint(view["buffer"]) == 0 and count and offset + count <= used, "GLB: invalid bufferView")
        _require("EXT_meshopt_compression" not in view.get("extensions", {}), "Export uncompressed GLB geometry")
    for image in images:
        _require(_uint(image["bufferView"]) < len(views), "GLB: missing embedded texture")
    for texture in _items(doc, "textures"):
        _require(_uint(texture["source"]) < len(images), "GLB: invalid embedded texture source")
    data = memoryview(raw)[end + 8:]
    return doc, [_Accessor(a, views, data) for a in _items(doc, "accessors")]


class _Accessor:
    """Bounded GLB stream, including interleaved vertex attributes; never expand the full buffer."""

    def __init__(self, spec, views, data):
        _require("sparse" not in spec, "Export dense, uncompressed GLB geometry")
        view = views[_uint(spec["bufferView"])]
        self.kind = spec["type"]
        self.component = _uint(spec["componentType"])
        self.normalized = spec.get("normalized", False)
        _require(isinstance(self.normalized, bool), "GLB: invalid normalized flag")
        self.layout = struct.Struct("<" + _COMPONENT[self.component] * _WIDTH[self.kind])
        self.count = _uint(spec["count"])
        self.stride = _uint(view.get("byteStride", self.layout.size))
        start = _uint(spec.get("byteOffset", 0))
        end = start + self.stride * (self.count - 1) + self.layout.size
        _require(self.count and self.stride >= self.layout.size and end <= view["byteLength"],
                 "GLB: accessor exceeds its bufferView")
        base = view.get("byteOffset", 0)
        self.data = data[base + start:base + end]

    def expect(self, kind, components=(5126,)):
        _require(self.kind == kind and self.component in components, f"GLB: invalid {kind} accessor")
        return self

    def at(self, index):
        return self.layout.unpack_from(self.data, index * self.stride)

    def __iter__(self):
        if self.stride == self.layout.size:
            return self.layout.iter_unpack(self.data)
        return (self.at(i) for i in range(self.count))


def _active_nodes(doc, nodes):
    # Match gltf_importer.cpp: default scene, scene 0, then all parentless nodes.
    parents = {}
    for i, node in enumerate(nodes):
        for child in node.get("children", []):
            _require(_uint(child) < len(nodes) and child not in parents, "GLB: invalid node hierarchy")
            parents[child] = i
    roots = set(range(len(nodes))) - parents.keys()
    scenes = _items(doc, "scenes")
    scene = scenes[_uint(doc.get("scene", 0))] if scenes or "scene" in doc else {}
    active = {_uint(i) for i in scene.get("nodes", [])} or roots.copy()
    _require(active <= roots, "GLB: invalid scene roots")
    pending = list(roots)
    for i in pending:
        children = nodes[i].get("children", [])
        pending.extend(children)
        if i in active:
            active.update(children)
    _require(len(pending) == len(nodes), "GLB: cyclic node hierarchy")
    return active, parents


def _triangles(primitive, attrs, streams):
    """Describe a triangle stream without materializing its indices or vertices."""
    mode = _uint(primitive.get("mode", 4))
    if mode not in (4, 5, 6) or "POSITION" not in attrs:
        return None
    _require("KHR_draco_mesh_compression" not in primitive.get("extensions", {}),
             "Export GLB geometry without Draco compression")
    pos = attrs["POSITION"].expect("VEC3")
    _require(all(a.count == pos.count for a in attrs.values()), "GLB: mismatched vertex counts")
    indices = None
    if "indices" in primitive:
        indices = streams[_uint(primitive["indices"])].expect("SCALAR", (5121, 5123, 5125))
    count = indices.count if indices else pos.count
    _require(mode != 4 or count % 3 == 0, "GLB: incomplete triangle list")
    return mode, pos, indices


def _has_area(a, b, c):
    x, y, z = b[0] - a[0], b[1] - a[1], b[2] - a[2]
    r, s, t = c[0] - a[0], c[1] - a[1], c[2] - a[2]
    return y * t != z * s or z * r != x * t or x * s != y * r


def _triangle_points(mode, pos, indices, matrix=None):
    """Ignore unused vertices and degenerate triangles, including strip connectors."""
    def vertex(i):
        return pos.at(indices.at(i)[0] if indices else i)

    def transform(p):
        x, y, z = p
        return (matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12],
                matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13],
                matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14])

    count = indices.count if indices else pos.count
    for k in range(2, count, 3 if mode == 4 else 1):
        a, b, c = vertex(0 if mode == 6 else k - 2), vertex(k - 1), vertex(k)
        if not _has_area(a, b, c):
            continue
        if matrix is not None:
            a, b, c = transform(a), transform(b), transform(c)
            if not _has_area(a, b, c):
                continue
        yield a
        yield b
        yield c


def _node_matrix(node):
    """Column-major glTF matrix or T * R * S, as in cgltfNodeMatrix."""
    def vector(key, size, default=None):
        v = node.get(key, default)
        _require(isinstance(v, list) and len(v) == size
                 and all(type(x) in (int, float) and abs(x) <= 3.4028235e38 for x in v),
                 f"GLB: invalid node {key}")
        return [float(x) for x in v]

    if "matrix" in node:
        m = vector("matrix", 16)
        _require(m[3::4] == [0, 0, 0, 1], "GLB: expected an affine node matrix")
        return m
    tx, ty, tz = vector("translation", 3, [0, 0, 0])
    sx, sy, sz = vector("scale", 3, [1, 1, 1])
    x, y, z, w = vector("rotation", 4, [0, 0, 0, 1])
    _require(abs(x*x + y*y + z*z + w*w - 1) < 1e-3, "GLB: invalid node rotation quaternion")
    return [(1 - 2 * (y*y + z*z)) * sx, 2 * (x*y + w*z) * sx, 2 * (x*z - w*y) * sx, 0,
            2 * (x*y - w*z) * sy, (1 - 2 * (x*x + z*z)) * sy, 2 * (y*z + w*x) * sy, 0,
            2 * (x*z + w*y) * sz, 2 * (y*z - w*x) * sz, (1 - 2 * (x*x + y*y)) * sz, 0,
            tx, ty, tz, 1]


def _placed_points(nodes, active, parents, draws):
    """Visit every instance, even when several active nodes use the same mesh."""
    identity = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    pending = [(i, None) for i in active if i not in parents]
    while pending:
        i, parent = pending.pop()
        node = nodes[i]
        m = _node_matrix(node)
        if parent is not None:
            m = [sum(parent[r + 4 * k] * m[c + k] for k in range(4))
                 for c in range(0, 16, 4) for r in range(4)]
            _require(all(abs(v) <= 3.4028235e38 for v in m), "GLB: invalid composed node transform")
        if m == identity:
            m = None  # Already baked into importer space; skip per-vertex matrix math.
        for stream in draws.get(node.get("mesh"), ()):
            yield from _triangle_points(*stream, m)
        pending.extend((child, m) for child in node.get("children", ()))


class _Bounds:
    def __init__(self):
        self.lo = [math.inf] * 3
        self.hi = [-math.inf] * 3

    def add(self, point):
        for i, v in enumerate(point):
            if v < self.lo[i]:
                self.lo[i] = v
            if v > self.hi[i]:
                self.hi[i] = v


def _low_end_hint(bounds, points):
    """Only suggest a low approach side opposite a broad, upright high back."""
    lo = bounds.lo
    dx, dy, dz = (hi - low for low, hi in zip(lo, bounds.hi))
    if dy < 0.5 * max(dx, dz) or min(dx, dz) < 0.15 * max(dx, dy, dz):
        return "unknown"
    # Use the silhouette, not vertex counts: generated meshes can have very uneven tessellation.
    top = _Bounds()
    ends = {side: _Bounds() for side in ("-X", "+X", "-Z", "+Z")}
    for x, y, z in points:
        p = ((x - lo[0]) / dx, (y - lo[1]) / dy, (z - lo[2]) / dz)
        if p[1] >= 0.80:
            top.add(p)
        if p[0] <= 0.25:
            ends["-X"].add(p)
        if p[0] >= 0.75:
            ends["+X"].add(p)
        if p[2] <= 0.25:
            ends["-Z"].add(p)
        if p[2] >= 0.75:
            ends["+Z"].add(p)

    for depth, width, axis in ((0, 2, "X"), (2, 0, "Z")):
        # The upper fifth must span the width but stay entirely in one half.
        if top.lo[width] > 0.20 or top.hi[width] < 0.80:
            continue
        if top.hi[depth] <= 0.45:
            front, back = "+" + axis, "-" + axis
        elif top.lo[depth] >= 0.55:
            front, back = "-" + axis, "+" + axis
        else:
            continue
        low, high = ends[front], ends[back]
        if (high.hi[1] >= 0.90 and high.lo[1] <= 0.45 and low.hi[1] <= 0.55
                and low.lo[width] <= 0.45 and low.hi[width] >= 0.55):
            return front
    return "unknown"


def _weighted_joints(skin, attrs, streams, active):
    joints = skin["joints"]
    _require(isinstance(joints, list) and joints and all(_uint(j) in active for j in joints)
             and len(set(joints)) == len(joints), "GLB: invalid skin joints")
    if "skeleton" in skin:
        _require(_uint(skin["skeleton"]) in active, "GLB: invalid skeleton root")
    if "inverseBindMatrices" in skin:
        bind = streams[_uint(skin["inverseBindMatrices"])].expect("MAT4")
        _require(bind.count >= len(joints) and all(math.isfinite(v) for row in bind for v in row),
                 "GLB: invalid inverse bind matrices")
    _require("JOINTS_0" in attrs and "WEIGHTS_0" in attrs, "Re-export the rig with JOINTS_0 and WEIGHTS_0")
    ids = attrs["JOINTS_0"].expect("VEC4", (5121, 5123))
    weights = attrs["WEIGHTS_0"].expect("VEC4", (5121, 5123, 5126))
    _require(not ids.normalized and (weights.component == 5126 or weights.normalized),
             "GLB: expected joint indices and float or normalized skin weights")
    used = set()
    for indices, row in zip(ids, weights):
        _require(all(math.isfinite(w) and w >= 0 for w in row), "GLB: invalid skin weights")
        for index, weight in zip(indices, row):
            if weight:
                _require(index < len(joints), "GLB: invalid skin joint index")
                used.add(joints[index])
    return used


# A small GLB can instantiate the same dense mesh many times. Bound the work
# independently of the byte limit; Studio requests at most 40k faces per prop.
_MAX_GEOMETRY_SAMPLES = 3_000_000


def _geometry(doc, streams, include_geometry):
    nodes, meshes, skins = (_items(doc, key) for key in ("nodes", "meshes", "skins"))
    materials = _items(doc, "materials")
    active, parents = _active_nodes(doc, nodes)
    uses = Counter()
    for i in active:
        node = nodes[i]
        if "mesh" not in node:
            continue
        mesh = _uint(node["mesh"])
        skin = _uint(node["skin"]) if "skin" in node else None
        uses[mesh, skin] += 1

    draws, bones = {}, set()
    static = not doc.get("animations")
    budget = _MAX_GEOMETRY_SAMPLES
    for (mesh, skin), copies in uses.items():
        primitives = []
        for prim in _items(meshes[mesh], "primitives"):
            if "material" in prim:
                _require(_uint(prim["material"]) < len(materials), "GLB: invalid mesh material")
            attrs = {name: streams[_uint(idx)] for name, idx in prim["attributes"].items()}
            stream = _triangles(prim, attrs, streams)
            if stream is None:
                continue
            mode, pos, indices = stream
            if include_geometry:
                count = indices.count if indices else pos.count
                budget -= pos.count + copies * (count if mode == 4 else 3 * count)
                _require(budget >= 0, "GLB: too much instanced geometry; simplify the model")
            _require(all(math.isfinite(v) for row in pos for v in row), "GLB: non-finite vertex position")
            if indices:
                _require(indices.stride == indices.layout.size and max(indices)[0] < pos.count,
                         "GLB: invalid triangle indices")
            if next(_triangle_points(*stream), None) is None:
                continue
            primitives.append(stream)
            if skin is not None or "JOINTS_0" in attrs or "WEIGHTS_0" in attrs or prim.get("targets"):
                static = False
            if skin is not None:
                bones.update(_weighted_joints(skins[skin], attrs, streams, active))
        if primitives:
            draws[mesh] = primitives
    _require(draws, "GLB: export a mesh with renderable triangles in the active scene")
    # Mixamo/Tripo clips can target a parent of the weighted bones.
    for node in list(bones):
        while node in parents and parents[node] not in bones:
            node = parents[node]
            bones.add(node)

    geometry = None
    if include_geometry:
        bounds = _Bounds()
        for point in _placed_points(nodes, active, parents, draws):
            bounds.add(point)
        _require(all(abs(v) <= 3.4028235e38 for v in bounds.lo + bounds.hi),
                 "GLB: no drawable triangles with finite bounds after node transforms")
        # Stream the same geometry a second time in relative coordinates; never store a vertex cloud.
        hint = _low_end_hint(bounds, _placed_points(nodes, active, parents, draws)) if static else "unknown"
        geometry = {"min": bounds.lo, "max": bounds.hi, "front_hint": hint}
    return active, bones, geometry


def _moves(sample, path, streams):
    """Check real keyframes, not just the presence of a channel or animation name."""
    times = streams[_uint(sample["input"])].expect("SCALAR")
    values = streams[_uint(sample["output"])].expect("VEC4" if path == "rotation" else "VEC3")
    interp = sample.get("interpolation", "LINEAR")
    cubic = interp == "CUBICSPLINE"
    _require(interp in ("LINEAR", "STEP", "CUBICSPLINE") and values.count == times.count * (3 if cubic else 1),
             "GLB: invalid animation sampler")
    last = -1
    for (time,) in times:
        _require(math.isfinite(time) and time >= 0 and time > last, "GLB: invalid animation key times")
        last = time
    first = values.at(1 if cubic else 0)
    moving = False
    for i, row in enumerate(values):
        _require(all(math.isfinite(v) for v in row), "GLB: invalid animation key values")
        if cubic and i % 3 != 1:  # [in tangent, value, out tangent] per key
            moving |= 0 < i < values.count - 1 and any(row)
        else:
            _require(path != "rotation" or any(row), "GLB: invalid animation quaternion")
            moving |= row != first
    return moving


def _animations(doc, streams, active, bones):
    names = []
    animated = False
    registered = set()
    for i, clip in enumerate(_items(doc, "animations")):
        name = clip.get("name") or f"animation_{i}"
        _require(isinstance(name, str) and name.isprintable(), "GLB: invalid animation name")
        # AnimationSystem registers only the first clip with a given name, including static poses.
        if name in registered:
            continue
        registered.add(name)
        samplers = _items(clip, "samplers")
        targets = set()
        for channel in _items(clip, "channels"):
            target = channel["target"]
            path = target["path"]
            if path not in ("rotation", "translation", "scale"):  # Morph weights are not imported.
                continue
            node = _uint(target["node"])
            _require(node < len(doc["nodes"]), "GLB: missing animation target")
            sample = samplers[_uint(channel["sampler"])]
            if _moves(sample, path, streams) and node in active:
                targets.add(node)
        if targets:
            names.append(name)
            animated |= bool(bones & targets)
    return names, animated


def inspect_glb(path: Path, *, require_rig=False, include_geometry=False) -> dict:
    """Inspect skin and clips, optionally measuring the active scene in importer space at rest."""
    try:
        doc, streams = _read_glb(path)
        active, bones, geometry = _geometry(doc, streams, include_geometry)
        names, animated = _animations(doc, streams, active, bones)
    except (OSError, UnicodeError, json.JSONDecodeError, struct.error, KeyError, IndexError,
            TypeError, AttributeError, RecursionError, OverflowError):
        raise ValueError("Invalid GLB 2.0 data or references; re-export a complete, uncompressed GLB") from None
    if require_rig and not bones:
        raise ValueError("Missing skinned mesh. Run rigging and export the GLB with skin, joints and weights.")
    if require_rig and not animated:
        raise ValueError("Missing skeletal animation. Bake a Mixamo/Tripo clip onto the rig and export it "
                         "with the skinned mesh in the same GLB.")
    result = {"rigged": bool(bones), "animations": names}
    if include_geometry:
        result["geometry"] = geometry
    return result


def _mesh(entity):
    # SceneLoader::buildEntity chooses just one mesh spec, even when the others look valid.
    components = entity.get("components")
    if "mesh" in entity:
        mesh = entity["mesh"]
    elif isinstance(entity.get("model"), str):
        mesh = entity
    else:
        mesh = components.get("mesh") if isinstance(components, dict) else None
    if not isinstance(mesh, dict) or mesh.get("visible") is False or not isinstance(mesh.get("model"), str):
        return None
    transform = entity.get("transform", {})
    scale = transform.get("scale", [1]) if isinstance(transform, dict) else None
    if (not isinstance(scale, list) or len(scale) not in (1, 3)
            or not all(type(v) in (int, float) and 0 < abs(v) <= 3.4028235e38 for v in scale)):
        return None
    return mesh


def _model_path(entity):
    mesh = _mesh(entity)
    return mesh["model"].removeprefix("./") if mesh else None


def existing_specs(project, paths):
    """Reuse measured props from the actual entry scene, not arbitrary unused files."""
    if not paths:
        return []
    scene = json.loads(rev.local(project, rev.SCENE).read_text(encoding="utf-8"))
    selected, visited = [], set()
    for entity in scene.get("entities", []):
        path = _model_path(entity) if isinstance(entity, dict) else None
        if path in paths and path not in visited:
            visited.add(path)
            try:
                info = inspect_glb(rev.local(project, path), include_geometry=True)
            except (OSError, ValueError):
                pass  # User imports need not match the Studio provider contract.
            else:
                selected.append(dict(kind="model", path=path, **info))
            if len(visited) == 3:
                break
    return selected


def layout_notes(project, specs):
    """Old scenes lack assembly intent. Suggest a camera-facing setup without mutating or vetoing them."""
    notes = []
    for spec in specs:
        if spec.get("kind") != "model" or "face_camera" in spec or not spec.get("geometry"):
            continue
        try:
            check_scene(project, [dict(spec, face_camera=True)])
        except ValueError as exc:
            notes.append(str(exc)[:240])
    return notes


def check_scene(project: Path, specs: list[dict]) -> None:
    """Require a visible, uniquely addressable entity per generated model in the actual entry scene."""
    paths = [s.get("path") for s in specs if s.get("kind") == "model"]
    if not paths:
        return
    try:
        manifest = json.loads(rev.local(project, rev.MANIFEST).read_text(encoding="utf-8"))
        root = manifest.get("asset_root", ".")
        root = project if root in (".", "./") else rev.local(project, root)
        entry = manifest["entry_scene"]
        scene = json.loads(rev.local(root, entry).read_text(encoding="utf-8"))
        entities = scene.get("entities")
    except (OSError, ValueError, AttributeError, KeyError, RecursionError):
        raise ValueError("Check genesis.project.json and provide a valid JSON entry_scene") from None
    entities = [e for e in entities if isinstance(e, dict)] if isinstance(entities, list) else []
    names = Counter(e.get("name", "Entity") for e in entities if isinstance(e.get("name", "Entity"), str))
    named = {e["name"]: e for e in entities if isinstance(e.get("name"), str)
             and e["name"].strip() and names[e["name"]] == 1}
    attached = {name: _model_path(e) for name, e in named.items()}
    for path in paths:
        _require(isinstance(path, str) and rev.MODEL.fullmatch(path), "Use a generated models/name.glb path")
        _require(rev.local(root, path).is_file(), f"Missing generated GLB: {path}. Regenerate the model.")
        if path not in attached.values():
            example = {"name": Path(path).stem, "mesh": {"model": path, "auto_normalize_size": 1.8}}
            raise ValueError(f"{entry}: add a visible, uniquely named entity with nonzero scale to entities: "
                             f"{json.dumps(example)}. The first animation autoplays.")
    if __package__:
        from .studio_layout import check_layout
    else:
        from studio_layout import check_layout
    for spec in specs:
        if spec.get("kind") == "model" and spec.get("geometry"):
            instances = [(named[n], _mesh(named[n])) for n, path in attached.items() if path == spec["path"]]
            # A camera need not be addressable by name for the Player to use it.
            check_layout(named, instances, spec, entities=entities)
