"""Conservative offline checks for the initial layout of generated 3D props."""
from itertools import product
import math


def _vector(value, default=0):
    if value is None:
        return (default,) * 3
    if not isinstance(value, list) or len(value) not in (1, 3) or not all(
            type(v) in (int, float) and abs(v) <= 3.4028235e38 for v in value):
        raise ValueError("Expected finite scene coordinates [x,y,z]")
    return tuple(value * 3 if len(value) == 1 else value)


def _rotate(point, euler, inverse=False):
    # TransformComponent::setEulerDegrees is Ry * Rx * Rz.
    coords = list(point)
    pitch, yaw, roll = euler
    steps = [(0, 1, roll), (1, 2, pitch), (2, 0, yaw)]
    for a, b, degrees in reversed(steps) if inverse else steps:
        angle = math.radians(-degrees if inverse else degrees)
        c, s = math.cos(angle), math.sin(angle)
        coords[a], coords[b] = c*coords[a] - s*coords[b], s*coords[a] + c*coords[b]
    return tuple(coords)


def _angles(transform):
    # Editor serializes rotations as [x,y,z,w]; authored Euler angles override them.
    if "euler" in transform:
        euler = transform["euler"]
        if not isinstance(euler, list) or len(euler) != 3:
            raise ValueError("Use transform.euler [pitch,yaw,roll] in degrees")
        return _vector(euler)
    if "rotation" not in transform:
        return (0, 0, 0)
    q = transform["rotation"]
    if not isinstance(q, list) or len(q) != 4 or not all(
            type(v) in (int, float) and abs(v) <= 3.4028235e38 for v in q):
        raise ValueError("Expected a rotation quaternion [x,y,z,w]")
    length = math.hypot(*q)
    if not length:
        return (0, 0, 0)
    x, y, z, w = (v/length for v in q)
    pitch = math.asin(min(1, max(-1, 2*(w*x-y*z))))
    if abs(math.cos(pitch)) < 1e-6:
        return math.degrees(pitch), math.degrees(2*math.atan2(y, w)), 0
    yaw = math.atan2(2*(x*z+w*y), 1-2*(x*x+y*y))
    roll = math.atan2(2*(x*y+w*z), 1-2*(x*x+z*z))
    return tuple(map(math.degrees, (pitch, yaw, roll)))


def _pose(entity, named):
    """Resolve a root or a child of a translation-only pivot. Skip ambiguous authored transforms."""
    t = entity.get("transform", {})
    if not isinstance(t, dict):
        return None
    pos = _vector(t.get("position"))
    parent = entity.get("parent")
    if parent:
        pivot = named.get(parent) if isinstance(parent, str) else None
        if (not pivot or pivot.get("parent") or any(k in pivot for k in ("model", "mesh"))
                or isinstance(pivot.get("components"), dict) and "mesh" in pivot["components"]):
            return None
        p = pivot.get("transform", {})
        if not isinstance(p, dict) or any(_angles(p)) or _vector(p.get("scale"), 1) != (1, 1, 1):
            return None
        pos = tuple(a+b for a, b in zip(pos, _vector(p.get("position"))))
    return pos, _angles(t), _vector(t.get("scale"), 1)


def _bounds(entity, mesh, geometry, pose):
    pos, angles, scale = pose
    size = mesh.get("auto_normalize_size", entity.get("auto_normalize_size", 0))
    if type(size) not in (int, float) or not abs(size) <= 3.4028235e38:
        raise ValueError("Use a numeric auto_normalize_size")
    align = mesh.get("ground_align", entity.get("ground_align", size > 0))
    if type(align) is not bool:
        raise ValueError("Use a boolean ground_align")
    intervals = list(zip(geometry["min"], geometry["max"]))
    longest = max(b-a for a, b in intervals)
    factor = size / longest if size > 0 and longest > 1e-4 else 1
    scale = tuple(s*factor for s in scale)
    offsets = [_rotate([v*s for v, s in zip(point, scale)], angles) for point in product(*intervals)]
    if align:
        x, y, z = zip(*offsets)
        pos = (pos[0]-(min(x)+max(x))/2, pos[1]-min(y), pos[2]-(min(z)+max(z))/2)
    points = [tuple(a+b for a, b in zip(pos, p)) for p in offsets]
    center = tuple((a+b)/2 for a, b in zip(points[0], points[-1]))
    half_size = tuple((b-a)*abs(s)/2 for (a, b), s in zip(intervals, scale))
    return points, center, half_size


def _outside(points, eye, angles, camera):
    # Reject only if all eight corners are outside the same clip plane. A large
    # object can be visible even if none of its corners are inside the frustum.
    ortho = camera.get("orthographic", False)
    near, far = camera.get("near", .05), camera.get("far", 500)
    field = camera.get("ortho_size", 10) if ortho else camera.get("fov", 60)
    if (type(ortho) is not bool
            or not all(type(v) in (int, float) and abs(v) <= 3.4028235e38 for v in (near, far, field))
            or near >= far or field <= 0 or (not ortho and (near <= 0 or field >= 180))):
        raise ValueError("Check camera near, far and field of view")
    planes = []
    for p in points:
        x, y, z = _rotate([a-b for a, b in zip(p, eye)], angles, inverse=True)
        h = field/2 if ortho else -z*math.tan(math.radians(field)/2)
        w = h*16/9  # Studio's 640x360 playtest viewport
        planes.append((-z-near, far+z, w-x, w+x, h-y, h+y))
    return any(max(values) < -1e-5 for values in zip(*planes))


def _turn_toward_camera(front, center, pose, eye, camera_angles, ortho):
    """Return a corrective yaw only for a known side with a clear horizontal viewing direction."""
    sides = {"+Z": (0, 0, 1), "+X": (1, 0, 0), "-Z": (0, 0, -1), "-X": (-1, 0, 0)}
    if front not in sides:
        return None
    # A mirror reverses only its own axis. Project the rotated side so even
    # a small tilt or an editor quaternion still permits a facing check.
    side = tuple(v if s > 0 else -v for v, s in zip(sides[front], pose[2]))
    fx, _, fz = _rotate(side, pose[1])
    if ortho:
        dx, _, dz = _rotate((0, 0, 1), camera_angles)
    else:
        dx, dz = eye[0]-center[0], eye[2]-center[2]
    if min(math.hypot(dx, dz), math.hypot(fx, fz)) < 1e-4:
        return None
    heading = math.atan2(dx, dz)
    if abs(math.remainder(math.degrees(heading - math.atan2(fx, fz)), 360)) > 60 + 1e-5:
        return round(math.remainder(math.degrees(heading - math.atan2(side[0], side[2])), 360), 1)
    return None


def check_layout(named, instances, spec, *, entities=None):
    geom = spec["geometry"]
    anchor = spec.get("anchor")
    if anchor and (anchor not in named or not any(e.get("parent") == anchor for e, _ in instances)):
        raise ValueError(f"{spec['path']}: mount the mesh under the named interaction pivot '{anchor}' via parent")
    cameras = []
    for node in named.values() if entities is None else entities:
        components = node.get("components", {})
        cam = components.get("camera") if isinstance(components, dict) else None
        if isinstance(cam, dict) and cam.get("active") is not False:
            cameras.append((node, cam))
    camera_pose = _pose(cameras[0][0], named) if len(cameras) == 1 else None
    failures = []
    checked = 0
    placements = set()
    for entity, mesh in instances:
        name = entity["name"]
        mounted = anchor and entity.get("parent") == anchor
        pose = _pose(entity, named)
        if pose is None:
            if mounted:
                raise ValueError(f"{name}: use a separate translation-only root pivot '{anchor}' without a mesh.")
            continue  # An unresolved parent must not suppress checks on other instances.
        points, center, half_size = _bounds(entity, mesh, geom, pose)
        # Compare ordered, transformed corners, not the raw authored pose: a
        # full turn or compensating normalization and scale can be identical.
        placement = tuple(round(v, 6) for point in points for v in point)
        if placement in placements:
            raise ValueError(f"{name}: duplicate {spec['path']} at the same pose. Remove the redundant instance.")
        placements.add(placement)
        if anchor:
            if not mounted:
                continue  # A decorative copy cannot stand in for the interactive instance.
            target = _pose(named[anchor], named)[0]
            # Undo rotation before testing the box: its world AABB also
            # contains empty wedges along the sides of a turned prop.
            offset = _rotate([a-b for a, b in zip(target, center)], pose[1], inverse=True)
            if any(abs(v) > h+1e-4 for v, h in zip(offset, half_size)):
                raise ValueError(f"{name}: '{anchor}' lies outside the mesh. Offset the mesh relative to its pivot.")
        if not camera_pose or spec.get("rigged") or spec.get("animations"):
            continue
        checked += 1
        eye, angles, _ = camera_pose
        camera = cameras[0][1]
        if _outside(points, eye, angles, camera):
            failures.append(f"{name} is outside the initial camera frustum. Check position, size and camera (-Z).")
            continue
        front = geom.get("front_hint")
        if spec.get("face_camera"):
            yaw = _turn_toward_camera(front, center, pose, eye, angles, camera.get("orthographic"))
            if yaw is not None:
                failures.append(f"{name}: low/open side {front} faces away or sideways. "
                                f"Try transform.euler [0,{yaw},0] and realign its pivot.")
    # Repeated scenery can extend offscreen; require only one usable instance per asset.
    if failures and len(failures) == checked:
        raise ValueError(failures[0])
