"""Build Ion Overpass's three cars. Run: python3 -B tools/ion_overpass/vehicles.py

No art inputs or dependencies. Units are metres, with the road at Y=0,
the nose at -Z and the chase camera looking at +Z-facing surfaces.
"""

from collections import defaultdict
from contextlib import contextmanager
import json
from math import cos, sin, sqrt, tau
from pathlib import Path
import struct


OUTPUT = Path(__file__).resolve().parents[2] / "games" / "ion_overpass" / "models"
SIDES = (-1, 1)
APEX_PORTS = tuple((s * .575, .328, 2.182) for s in SIDES)


def paint(name, rgb, metal, rough, glow=(0, 0, 0)):
    """Linear colour factors, including the small amount of night fill."""
    return {
        "name": name,
        "pbrMetallicRoughness": {
            "baseColorFactor": [*rgb, 1],
            "metallicFactor": metal,
            "roughnessFactor": rough,
        },
        "emissiveFactor": glow,
    }


COMMON = {
    "tire": paint("Carbon rubber", (.009, .011, .019), .04, .79),
    "metal": paint("Iris titanium", (.036, .044, .115), .63, .29, (.007, .009, .025)),
    "glass": paint("Solar glass", (.008, .023, .051), .38, .15, (.003, .009, .021)),
    "alloy": paint("Machined alloy", (.48, .58, .72), .72, .24, (.036, .051, .073)),
    "red": paint("Pulse ruby", (.88, .004, .043), .09, .24, (1, .003, .053)),
    "ice": paint("Arc white", (.73, .94, 1), .05, .16, (.57, .976, 1)),
}


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def unit(a):
    length = sqrt(dot(a, a))
    if length < 1e-10:
        raise ValueError(f"Degenerate normal {a}")
    return tuple(x / length for x in a)


def normal(a, b, c):
    x, y, z = sub(b, a)
    u, v, w = sub(c, a)
    return unit((y*w - z*v, z*u - x*w, x*v - y*u))


def bounds(points):
    return [list(map(f, zip(*points))) for f in (min, max)]


def sample(rows, z):
    """Interpolate a station of a longitudinal body profile."""
    for a, b in zip(rows, rows[1:]):
        if a[0] <= z <= b[0]:
            t = (z - a[0]) / (b[0] - a[0])
            return tuple(x + t * (y - x) for x, y in zip(a[1:], b[1:]))
    raise ValueError(z)


def bevel(x, y, w, h, r):
    """Octagonal outline, full width and height."""
    l, b, u, t = x-w/2, y-h/2, x+w/2, y+h/2
    return [(l+r, b), (u-r, b), (u, b+r), (u, t-r),
            (u-r, t), (l+r, t), (l, t-r), (l, b+r)]


def circle(x, y, r, n):
    return [(x+r*cos(tau*i/n), y+r*sin(tau*i/n)) for i in range(n)]


class Car:
    def __init__(self, name, **palette):
        self.name = name
        self.palette = {**COMMON, **palette}
        self.faces = defaultdict(list)
        self.smoothing = defaultdict(list)
        self.pair = False

    @contextmanager
    def mirrored(self):
        """Model on the right, then reflect in X, reversing the winding."""
        assert not self.pair
        self.pair = True
        try:
            yield
        finally:
            self.pair = False

    def face(self, mat, *points, smooth=None):
        for i in range(1, len(points)-1):
            tri = (points[0], points[i], points[i+1])
            self.triangle(mat, tri, smooth)
            if self.pair:
                self.triangle(mat, tuple((-x, y, z) for x, y, z in reversed(tri)), smooth)

    def triangle(self, mat, tri, smooth):
        n = normal(*tri)
        self.faces[mat].append((tri, n, smooth))
        if smooth is not None:
            for p in tri:
                self.smoothing[smooth, p].append(n)

    def batch(self, mat):
        # Weld only matching position/normal pairs. Share smooth normals even
        # across paint breaks, but leave crisp tooling edges on the coachwork.
        vertices = {}
        indices = []
        for tri, n, smooth in self.faces[mat]:
            for p in tri:
                v = n
                if smooth is not None:
                    nearby = [u for u in self.smoothing[smooth, p] if dot(u, n) > .80]
                    v = unit(tuple(map(sum, zip(*nearby))))
                key = tuple(round(x, 7) for x in (*p, *v))
                indices.append(vertices.setdefault(key, len(vertices)))
        return [v[:3] for v in vertices], [v[3:] for v in vertices], indices

    def loft(self, axis, rings, mat, *, smooth=False):
        """Sweep closed sections. X uses (z,y), Y uses (x,z), Z uses (x,y).

        Each strip can have its own material. The profile may turn back
        along the axis, e.g. for a recessed wheel or exhaust lip.
        """
        def project(t, a, b):
            if axis == "x":
                return t, b, a
            if axis == "y":
                return a, t, b
            return a, b, t

        contour = rings[0][1]
        area = sum(a*d - b*c for (a, b), (c, d) in zip(contour, contour[1:]+contour[:1]))
        order = 1 if (area > 0) == (axis == "z") else -1
        rows = [[project(t, a, b) for a, b in pts[::order]] for t, pts in rings]
        group = object() if smooth else None
        for i, (p, q) in enumerate(zip(rows, rows[1:])):
            color = mat if isinstance(mat, str) else mat[i]
            assert len(p) == len(q)
            for j in range(len(p)):
                self.face(color, p[j-1], p[j], q[j], q[j-1], smooth=group)
        self.face(mat if isinstance(mat, str) else mat[0], *reversed(rows[0]))
        self.face(mat if isinstance(mat, str) else mat[-1], *rows[-1])

    def slab(self, axis, lo, hi, pts, mat):
        self.loft(axis, [(lo, pts), (hi, pts)], mat)

    def panel(self, mat, z, x, y, w, h, bevel_size, depth=.025):
        self.slab("z", z-depth, z, bevel(x, y, w, h, bevel_size), mat)


def wheels(m, axles, outer, r, width, spokes, accent):
    """Closed tires with a turned rim, inset well, swept spokes and hub."""
    hero = m.name == "apex"
    steps = 32 if hero else 16
    with m.mirrored():
        for z in axles:
            def ring(offset, radius):
                return outer+offset, circle(z, r, radius*r, steps)

            profile = [ring(-width, .88), ring(-width+.03, .99)]
            if hero:
                for x in (-.19, -.105):
                    profile.extend([ring(x-.01, 1), ring(x, .976), ring(x+.01, 1)])
            profile.extend([ring(-.045, 1), ring(0, .89), ring(0, .762)])
            colors = ["tire"] * len(profile)
            if hero:
                profile.extend([ring(-.013, .755), ring(.004, .733), ring(.005, .68),
                                ring(-.011, .61), ring(-.016, .28)])
                colors.extend(["metal", accent, "alloy", "metal"])
            else:
                profile.extend([ring(-.005, .746), ring(.004, .65), ring(-.016, .28)])
                colors.extend([accent, "metal"])
            m.loft("x", profile, colors, smooth=True)
            for i in range(spokes):
                angle = i*tau/spokes
                blade = [(z+r*d*sin(angle+t), r+r*d*cos(angle+t))
                         for d, t in ((.16, -.42), (.67, .06), (.67, .29), (.16, .39))]
                m.slab("x", outer-.012, outer+.008, blade, "alloy")
            hub = [ring(-.018, .26), ring(.011, .23), ring(.016, .137)]
            m.loft("x", hub if hero else hub[::2], ["metal", accent] if hero else accent)


def shell(m, profile, axles, r, arch, belt):
    """Continuous shoulder surfaces with real arch cutouts and wheel wells.

    Each design station specifies Z, half-beam, centre and fender heights.
    Add more stations along circular arches, independent of the paint breaks.
    """
    hero = m.name == "apex"
    zs = {row[0] for row in profile}
    steps = 16 if hero else 10
    gap = r + .034
    for z in axles:
        zs.update(round(z+gap*cos(tau*i/(2*steps)), 7) for i in range(steps+1))
        zs.update(round(z+s*(gap+.012), 7) for s in SIDES)
    rows = []
    for z in sorted(zs):
        w, y, h = sample(profile, z)
        d = min(abs(z-a) for a in axles)
        bottom = r+sqrt(max(0, gap*gap-d*d)) if d < gap+1e-6 else .19
        # Half section clockwise from the ridge down into the wheel well.
        xy = [(0, y), (.43*w, y-.005), (.635*w, y-.014), (.697*w, (h+y)/2-.018),
              (.78*w, h-.004), (.89*w, h), (.965*w, h-.022), (w, h-.064),
              (w, bottom+.046), (w-.014, bottom+.012), (w-.033, bottom),
              (.59, bottom), (.59, .14), (0, .14)]
        assert xy[7][1] > xy[8][1], (m.name, z, h, bottom)
        rows.append([(x, height, z) for x, height in xy])
    colors = ["body", "body", belt, belt, "body", "body", "body",
              "body", arch, "metal", "tire", "tire", "tire"]
    with m.mirrored():
        for p, q in zip(rows, rows[1:]):
            for j, color in enumerate(colors):
                m.face(color, p[j], q[j], q[j+1], p[j+1], smooth="hull")
        for row in (rows[0], rows[-1]):
            hub = (0, .44, row[0][2])
            for i, (a, b) in enumerate(zip(row, row[1:])):
                if row is rows[-1]:
                    a, b = b, a
                m.face("body" if i < 8 else "metal", hub, a, b)


def canopy(m, stations, roof, rail):
    """Wraparound glass with a framed roof and tapered flying buttresses.

    Rows give longitudinal position, crown, half-glass width, sill beam,
    sill height and the material of the central panel up to the next row.
    """
    last = None
    with m.mirrored():
        for z, top, a, b, sill, center in stations:
            xy = [(0, top), (.19*a, top-.001), (.26*a, top-.002),
                  (.70*a, top-.009), (a, top-.031),
                  (a+.035, top-.037), (a+.083, top-.061),
                  (b-.022, sill+.045), (b, sill), (b-.045, sill-.09), (0, sill-.11)]
            row = [(x, y, z) for x, y in xy]
            if last is not None:
                c = roof if fill == "roof" else fill
                crown = [rail, "metal"] if fill == "roof" else [c, c]
                mats = crown + [c, c, rail, "body", "glass", "metal", "body", "metal"]
                for j, mat in enumerate(mats):
                    m.face(mat, last[j], row[j], row[j+1], last[j+1], smooth="canopy")
            else:
                m.face("glass", *row)
            last, fill = row, center
        m.face("glass", *reversed(last))


def apex_wing(m):
    # Cranked airfoil with upswept tips. The negative space below the span
    # keeps the glazing, deck vents and the tail signature visible at speed.
    sections = [
        (0, 1.068, 1.814, .22), (.38, 1.059, 1.81, .215),
        (.74, 1.106, 1.865, .20), (.87, 1.141, 1.90, .2),
        (.955, 1.164, 1.934, .211),
    ]
    wing = []
    for x, y, z, chord in sections:
        wing.append((x, [(z, y), (z+chord*.22, y-.033), (z+chord, y+.003),
                         (z+chord, y+.039), (z+chord*.38, y+.035), (z, y+.019)]))
    span = [(-x, shape) for x, shape in wing[:0:-1]] + wing
    m.loft("x", span, ["mint", "body", "metal", "metal",
                       "metal", "metal", "body", "mint"])
    with m.mirrored():
        # Twin swept pylons, contrasting edge inlays and clipped end fences.
        m.slab("x", .376, .434, [(1.586, .852), (1.791, 1.07), (1.986, 1.08),
                                  (1.825, .853)], "metal")
        m.slab("x", .434, .445, [(1.698, .88), (1.866, 1.048),
                                  (1.912, 1.051), (1.754, .88)], "mint")
        m.slab("x", .944, .986, [(1.82, 1.079), (1.89, 1.202), (2.176, 1.257),
                                  (2.143, 1.107), (2.068, 1.06)], "metal")
        m.slab("x", .986, .998, [(1.85, 1.112), (1.901, 1.197), (2.166, 1.244),
                                   (2.131, 1.177)], "mint")
    m.panel("mint", 2.042, 0, 1.09, .72, .027, .007, .018)
    m.panel("red", 2.05, 0, 1.09, .258, .026, .007, .014)


def apex_tail(m):
    # The upper tail is a single dark visor; the lower one is an open
    # diffuser with two flared plasma outlets. Keep highlights thick enough
    # to read from the chase view, even at a small fraction of screen width.
    m.loft("z", [(2.022, bevel(0, .68, 1.89, .371, .094)),
                 (2.082, bevel(0, .676, 1.852, .331, .087)),
                 (2.1, bevel(0, .674, 1.795, .285, .067))], ["metal", "glass"])
    m.loft("z", [(2.008, bevel(0, .317, 1.875, .383, .095)),
                 (2.12, bevel(0, .32, 1.734, .338, .092)),
                 (2.147, bevel(0, .315, 1.596, .287, .089))], ["metal", "tire"])
    # Roll a ceramic bumper up over the diffuser at each corner.
    m.loft("x", [(x, bevel(2.086, y, .097, h, .014)) for x, y, h in [
        (-.936, .581, .111), (-.811, .512, .077), (-.333, .496, .064),
        (0, .487, .042), (.333, .496, .064), (.811, .512, .077), (.936, .581, .111)
    ]], "body")
    # A pair of low, cambered cooling vanes at the base of the rear glass.
    for z, y in ((1.112, 1.056), (1.247, 1.002)):
        m.loft("x", [(x, bevel(z, y-drop, .066, .033, .008)) for x, drop in [
            (-.539, .032), (-.38, .012), (0, 0), (.38, .012), (.539, .032)
        ]], "metal")
    m.panel("metal", 2.156, 0, .36, .697, .202, .048)
    for y in (.33, .366, .402):
        m.panel("tire", 2.163, 0, y, .59, .019, .006, .016)
    m.panel("red", 2.17, 0, .288, .193, .037, .008)
    with m.mirrored():
        # Rising upper stroke and three broken return strokes.
        blade = [(.101, .65, .042), (.364, .662, .077), (.756, .746, .08),
                 (.881, .753, .063)]
        for mat, z, extra in (("pink", 2.118, .028), ("red", 2.132, 0)):
            m.loft("x", [(x, bevel(z, y, .032, h+extra, .007))
                         for x, y, h in blade], mat)
        m.slab("z", 2.096, 2.127, [(.887, .78), (.905, .739), (.84, .603),
                                    (.766, .603)], "red")
        for x in (.492, .635):
            m.slab("z", 2.096, 2.13, [(x, .566), (x+.11, .581),
                                       (x+.139, .625), (x+.029, .61)], "pink")
        m.slab("z", 2.025, 2.085, [(.974, .69), (.98, .403),
                                    (.912, .243), (.812, .425)], "mint")
        # Two crossing vanes make up the badge in the gap in the lightbar.
        m.slab("z", 2.095, 2.134, [(.009, .597), (.077, .708), (.044, .708),
                                    (.009, .662)], "ice")
        x, y, z = APEX_PORTS[1]
        nozzle = [(2.092, .494, .283), (2.177, .443, .254), (2.19, .412, .223),
                  (2.19, .375, .189), (2.167, .341, .161), (2.167, .314, .143),
                  (z, .292, .128)]
        m.loft("z", [(t, bevel(x, y, w, h, h*.35)) for t, w, h in nozzle],
               ["metal", "alloy", "metal", "ion", "glass", "ion"])
        m.panel("ice", 2.184, x, y, .22, .058, .024, .01)
        for a in (.124, .298, .786):
            m.slab("x", a-.015, a+.015, [(1.72, .169), (2.16, .291),
                                         (2.2, .109), (1.86, .109)], "metal")
        # A vent below the wing, three formed louvers and tall fin roots.
        m.slab("y", .871, .917, [(.113, 1.34), (.567, 1.34),
                                  (.517, 1.782), (.075, 1.716)], "tire")
        for t in (1.432, 1.522, 1.612):
            m.slab("y", .912, .935, [(.101, t), (.538, t+.038),
                                      (.536, t+.078), (.10, t+.041)], "metal")
        m.loft("z", [(z, bevel(x, y, w, h, .012)) for z, x, y, w, h in [
            (.412, .513, 1.203, .096, .072), (.814, .575, 1.099, .112, .129),
            (1.367, .667, .951, .125, .148), (1.869, .747, .92, .118, .058)
        ]], "body")


def apex():
    m = Car("apex",
            body=paint("Ceramic frost", (.88, .956, 1), .21, .235, (.137, .158, .181)),
            mint=paint("Glacial mint", (.016, .81, .61), .24, .23, (.004, .22, .164)),
            ion=paint("Ion cyan", (.006, .85, 1), .08, .18, (.006, .912, 1)),
            pink=paint("Laser rose", (.712, .002, .131), .17, .27, (.942, .002, .215)))
    axles = (-1.35, 1.36)
    wheels(m, axles, .993, .348, .298, 7, "mint")
    shell(m, [
        (-2.115, .828, .567, .59), (-2.052, .914, .601, .655),
        (-1.792, .989, .673, .802), (-1.55, 1.012, .731, .858),
        (-1.32, 1.016, .778, .863), (-1.065, .994, .799, .832),
        (-.72, .944, .786, .795), (-.29, .932, .791, .801),
        (.21, .937, .807, .839), (.78, .985, .841, .895),
        (1.075, 1.016, .867, .926), (1.4, 1.025, .89, .954),
        (1.73, 1.015, .902, .95), (1.95, .99, .888, .917),
        (2.047, .94, .858, .876),
    ], axles, .348, "metal", "mint")
    canopy(m, [
        (-1.222, .779, .542, .772, .644, "glass"),
        (-1.094, .864, .564, .799, .735, "glass"),
        (-.663, 1.121, .495, .792, .801, "glass"),
        (-.404, 1.235, .441, .777, .814, "metal"),
        (-.357, 1.251, .431, .773, .816, "roof"),
        (-.073, 1.297, .416, .771, .829, "roof"),
        (.165, 1.3, .424, .776, .842, "roof"),
        (.421, 1.268, .452, .787, .854, "metal"),
        (.467, 1.257, .457, .79, .858, "glass"),
        (.862, 1.134, .519, .805, .878, "glass"),
        (1.228, .994, .561, .82, .866, "glass"),
        (1.462, .891, .591, .824, .77, "glass"),
    ], "body", "mint")
    # Broad front splitter, twin nacelles and a narrow daylight signature.
    m.loft("z", [(-2.2, bevel(0, .165, 1.785, .058, .018)),
                 (-2.016, bevel(0, .185, 1.944, .112, .039)),
                 (-1.79, bevel(0, .204, 1.939, .088, .039))], ["mint", "metal"])
    m.panel("metal", -2.103, 0, .334, 1.527, .272, .085, .063)
    with m.mirrored():
        m.slab("z", -2.15, -2.094, [(.231, .466), (.399, .442), (.821, .462),
                                    (.814, .562), (.676, .551)], "glass")
        m.slab("z", -2.165, -2.144, [(.318, .476), (.51, .469),
                                      (.788, .507), (.791, .546)], "ice")
        m.loft("z", [(-1.892, bevel(.373, .635, .217, .042, .016)),
                     (-1.55, bevel(.303, .729, .134, .036, .013)),
                     (-1.268, bevel(.235, .779, .055, .036, .012))], "metal")
        # Side blade follows the pinched waist, opening ahead of the rear tire.
        m.loft("z", [(-.937, bevel(.913, .205, .123, .105, .025)),
                     (.215, bevel(.925, .187, .129, .082, .027)),
                     (.93, bevel(.956, .237, .122, .209, .024))], "metal")
        m.slab("x", .923, 1.002, [(-.27, .266), (.923, .751), (.929, .324),
                                  (.678, .248)], "metal")
        m.slab("x", .997, 1.014, [(.211, .36), (.865, .657), (.786, .388)], "tire")
        m.slab("x", .967, 1.018, [(-.866, .205), (.76, .267), (.895, .195),
                                   (.724, .165)], "mint")
        m.slab("x", .74, .953, [(-.708, .81), (-.601, .835),
                                 (-.598, .897), (-.665, .891)], "metal")
        m.loft("z", [(-.746, bevel(.936, .93, .092, .061, .018)),
                     (-.629, bevel(.941, .929, .165, .099, .029)),
                     (-.609, bevel(.941, .929, .148, .088, .027))], ["mint", "glass"])
    apex_tail(m)
    apex_wing(m)
    return m


def comet():
    """Compact amber fastback: rounded cabin, twin portholes, short ducktail."""
    m = Car("comet",
            body=paint("Burnt mandarin", (1, .176, .009), .28, .288, (.178, .029, .001)),
            honey=paint("Honey gold", (1, .528, .027), .34, .24, (.235, .097, .002)))
    axles = (-1.293, 1.247)
    wheels(m, axles, .922, .33, .237, 5, "honey")
    shell(m, [
        (-2.092, .748, .658, .644), (-1.986, .861, .73, .706),
        (-1.633, .933, .814, .814), (-1.259, .95, .865, .891),
        (-.69, .915, .901, .915), (.19, .908, .938, .942),
        (.936, .94, .966, .977), (1.364, .95, .98, .989),
        (1.785, .933, .955, .968), (1.994, .893, .902, .909),
        (2.078, .793, .844, .851),
    ], axles, .33, "metal", "body")
    canopy(m, [
        (-1.08, .874, .573, .824, .745, "glass"),
        (-.869, 1.036, .563, .831, .898, "glass"),
        (-.318, 1.362, .489, .8, .935, "roof"),
        (-.062, 1.417, .493, .799, .937, "roof"),
        (.456, 1.419, .512, .824, .959, "roof"),
        (.767, 1.38, .537, .844, .986, "glass"),
        (1.003, 1.31, .55, .849, .997, "glass"),
        (1.588, .973, .642, .862, .846, "glass"),
    ], "metal", "honey")
    m.loft("z", [(-2.15, bevel(0, .355, 1.528, .28, .102)),
                 (-2.022, bevel(0, .358, 1.693, .369, .123))], "metal")
    m.loft("z", [(1.938, bevel(0, .936, 1.664, .089, .037)),
                 (2.101, bevel(0, .986, 1.721, .071, .026))], "body")
    m.panel("honey", 2.107, 0, 1.013, 1.63, .04, .015, .131)
    m.panel("metal", 2.1, 0, .679, 1.598, .298, .126, .079)
    m.panel("honey", 2.117, 0, .685, .278, .045, .021)
    m.panel("metal", 2.121, 0, .277, 1.663, .236, .101, .149)
    m.panel("alloy", 2.13, 0, .323, .481, .104, .022)
    with m.mirrored():
        for x, r in ((.616, .119), (.381, .094)):
            m.loft("z", [(2.069, circle(x, .675, r+.021, 16)),
                         (2.122, circle(x, .675, r, 16)),
                         (2.136, circle(x, .675, r*.45, 16))], ["tire", "red"])
            m.slab("z", 2.13, 2.14, circle(x, .675, r*.46, 16), "glass")
        m.loft("z", [(2.073, circle(.626, .273, .097, 12)),
                     (2.15, circle(.626, .273, .081, 12)),
                     (2.15, circle(.626, .273, .061, 12)),
                     (2.129, circle(.626, .273, .057, 12))], ["metal", "alloy", "tire"])
        m.panel("ice", -2.064, .557, .562, .359, .104, .048, .061)
        m.slab("x", .889, .94, [(-.909, .21), (.834, .214), (.849, .374),
                                 (-.86, .274)], "honey")
        m.slab("x", .901, .92, [(.079, .787), (.31, .787), (.317, .821),
                                 (.067, .821)], "metal")
        m.loft("z", [(-.706, bevel(.863, .988, .093, .059, .012)),
                     (-.595, bevel(.867, .991, .154, .104, .027))], "honey")
    return m


def transit():
    """High-roof delivery van, wraparound cab and split rear cargo doors."""
    m = Car("transit",
            body=paint("Orbital violet", (.121, .084, .684), .226, .319, (.03, .019, .149)),
            flash=paint("Signal yellow", (1, .76, .007), .167, .28, (.421, .278, .002)))
    axles = (-1.457, 1.499)
    wheels(m, axles, 1.013, .365, .248, 6, "alloy")
    shell(m, [
        (-2.329, .883, .971, .975), (-2.205, .994, 1.047, 1.048),
        (-1.817, 1.05, 1.113, 1.108), (1.994, 1.05, 1.113, 1.108),
        (2.194, 1.031, 1.097, 1.084), (2.31, .93, 1.076, 1.062),
    ], axles, .365, "metal", "body")
    # Each horizontal cut contains its own windscreen rake and pillar bevel.
    m.loft("y", [
        (.934, bevel(0, .055, 2.026, 4.505, .12)),
        (1.132, bevel(0, .106, 2.022, 4.408, .124)),
        (1.969, bevel(0, .371, 1.969, 3.852, .136)),
        (2.128, bevel(0, .428, 1.924, 3.711, .153)),
        (2.212, bevel(0, .433, 1.758, 3.562, .132)),
    ], "body")
    m.loft("z", [(-2.113, bevel(0, 1.153, 1.776, .062, .027)),
                 (-1.638, bevel(0, 1.95, 1.72, .19, .048))], "glass")
    m.panel("metal", -2.262, 0, .371, 1.938, .336, .082, .138)
    m.panel("metal", -2.302, 0, .773, 1.701, .257, .079, .054)
    m.panel("flash", -2.338, 0, .799, .81, .044, .014)
    m.panel("metal", 2.4, 0, .364, 1.976, .36, .093, .176)
    m.panel("alloy", 2.374, 0, .715, .445, .119, .022, .084)
    m.panel("metal", 2.316, 0, 1.311, 1.58, 1.534, .066, .053)
    m.panel("red", 2.324, 0, 2.12, .685, .056, .018, .082)
    with m.mirrored():
        # The high yellow belt steps down behind the sliding side doors.
        m.slab("x", .954, 1.015, [(-1.951, 1.223), (-1.466, 1.923),
                                   (-.532, 1.923), (-.532, 1.174)], "glass")
        m.slab("x", .956, 1.019, [(-.415, 1.223), (-.415, 1.841),
                                   (1.92, 1.841), (1.977, 1.223)], "metal")
        m.slab("x", 1.005, 1.027, [(-.402, 1.222), (-.402, 1.807),
                                   (1.886, 1.807), (1.94, 1.222)], "body")
        m.slab("x", .994, 1.035, [(-1.955, 1.072), (-1.935, 1.19),
                                   (.65, 1.19), (.509, 1.03)], "flash")
        for z in (.657, .895, 1.133):
            m.slab("x", 1.018, 1.036, [(z, 1.218), (z+.135, 1.218),
                                       (z+.479, 1.697), (z+.344, 1.697)], "flash")
        m.slab("x", 1.018, 1.05, [(-.936, .214), (-.948, .346),
                                   (1.032, .346), (1.052, .211)], "metal")
        m.panel("ice", -2.341, .657, .806, .332, .105, .028)
        m.panel("body", 2.337, .397, 1.312, .751, 1.487, .062, .044)
        m.panel("glass", 2.347, .391, 1.547, .647, .705, .079)
        m.slab("z", 2.333, 2.359, [(.034, .904), (.774, 1.029),
                                    (.774, 1.173), (.034, 1.048)], "flash")
        m.panel("metal", 2.342, .87, 1.044, .178, 1.015, .052, .123)
        for y, h in ((.737, .212), (1.266, .516)):
            m.panel("red", 2.36, .87, y, .111, h, .032, .04)
        m.panel("ice", 2.359, .87, .921, .108, .064, .018)
        m.panel("flash", 2.297, .773, 2.121, .207, .069, .018, .106)
        m.panel("flash", 2.391, .705, .565, .332, .051, .012, .091)
        m.slab("y", 2.193, 2.25, bevel(.735, .471, .089, 3.155, .042), "metal")
        for x in (.235, .463):
            m.slab("y", 2.19, 2.24, bevel(x, .596, .099, 2.833, .041), "body")
    return m


def glb(m):
    """A single mesh. Each material owns one indexed triangle primitive."""
    primitives, views, accessors = [], [], []
    data = bytearray()

    def accessor(values, indices=False, position=False):
        start = len(data)
        if indices:
            data.extend(struct.pack(f"<{len(values)}H", *values))
        else:
            for v in values:
                data.extend(struct.pack("<3f", *v))
        entry = {"bufferView": len(views), "componentType": 5123 if indices else 5126,
                 "type": "SCALAR" if indices else "VEC3", "count": len(values)}
        if position:
            entry["min"], entry["max"] = bounds(values)
        views.append({"buffer": 0, "byteOffset": start, "byteLength": len(data)-start,
                      "target": 34963 if indices else 34962})
        data.extend(b"\0" * (-len(data) % 4))
        accessors.append(entry)
        return len(accessors)-1

    for i, mat in enumerate(m.faces):
        points, normals, indices = m.batch(mat)
        primitives.append({
            "attributes": {"POSITION": accessor(points, position=True),
                           "NORMAL": accessor(normals)},
            "indices": accessor(indices, indices=True), "material": i, "mode": 4,
        })

    doc = {
        "asset": {"version": "2.0", "generator": "Ion Overpass / vehicles.py"},
        "scene": 0,
        "scenes": [{"name": m.name, "nodes": [0]}],
        "nodes": [{"name": m.name, "mesh": 0}],
        "meshes": [{"name": m.name, "primitives": primitives}],
        "materials": [m.palette[mat] for mat in m.faces],
        "buffers": [{"byteLength": len(data)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    metadata = json.dumps(doc, separators=(",", ":"), allow_nan=False).encode()
    metadata += b" " * (-len(metadata) % 4)
    header = struct.pack("<4sIII4s", b"glTF", 2, 28+len(metadata)+len(data), len(metadata), b"JSON")
    return header + metadata + struct.pack("<I4s", len(data), b"BIN\0") + data


def validate(blob):
    """Check the actual float32/index payload before publishing a model."""
    magic, version, size, n, tag = struct.unpack_from("<4sIII4s", blob)
    assert (magic, version, size, tag) == (b"glTF", 2, len(blob), b"JSON")
    doc = json.loads(blob[20:20+n])
    data = memoryview(blob)[28+n:]
    assert struct.unpack_from("<I4s", blob, 20+n) == (len(data), b"BIN\0")
    assert doc["buffers"] == [{"byteLength": len(data)}]

    def read(i, fmt):
        a = doc["accessors"][i]
        view = doc["bufferViews"][a["bufferView"]]
        start = view["byteOffset"]
        end = start + view["byteLength"]
        assert start % 4 == 0 and end <= len(data)
        assert end-start == a["count"] * struct.calcsize(fmt)
        return list(struct.iter_unpack(fmt, data[start:end]))

    primitives = doc["meshes"][0]["primitives"]
    assert len(primitives) == len(doc["materials"]) <= 10
    triangles = 0
    points = []
    for i, p in enumerate(primitives):
        assert p["material"] == i and p["mode"] == 4
        pos = read(p["attributes"]["POSITION"], "<3f")
        normals = read(p["attributes"]["NORMAL"], "<3f")
        indices = [k for k, in read(p["indices"], "<H")]
        assert len(normals) == len(pos) and max(indices) < len(pos) < 65536
        assert all(abs(dot(v, v)-1) < 1e-5 for v in normals)
        assert len(indices) % 3 == 0
        for j in range(0, len(indices), 3):
            tri = indices[j:j+3]
            face = normal(*(pos[k] for k in tri))
            assert all(dot(face, normals[k]) > .79 for k in tri)
        points.extend(pos)
        triangles += len(indices)//3
    lo, hi = [[round(x, 6) for x in v] for v in bounds(points)]
    assert lo[1] == 0 and lo[0] == -hi[0] and lo[2] == -hi[2]
    print(f"{doc['nodes'][0]['name']}: {len(primitives)} batches, {triangles} triangles, "
          f"AABB {lo} to {hi}, {size} bytes")


if __name__ == "__main__":
    OUTPUT.mkdir(parents=True, exist_ok=True)
    for make_car in (apex, comet, transit):
        car = make_car()
        binary = glb(car)
        validate(binary)
        (OUTPUT / f"{car.name}.glb").write_bytes(binary)
    print("Apex nozzle centers:", APEX_PORTS)
