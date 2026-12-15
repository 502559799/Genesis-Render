"""Author Ion Overpass's tileable materials and editable ECS scene (offline only)."""

import argparse
import json
import random
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


ROOT = Path(__file__).resolve().parents[2] / "games/ion_overpass"
TEX = ROOT / "textures"


def rgb(array):
    return Image.fromarray(np.clip(array, 0, 255).astype("uint8"))


def skyline():
    # A distant matte on a world-space plane. The bridge, nearby skyline,
    # cars, lamps and road are separate geometry in front of it.
    rng = random.Random(712)
    w, h = 2048, 1024
    y, x = np.mgrid[:h, :w].astype("f")
    horizon = np.exp(-abs(y - 512) / 139)[..., None]
    sky = [11, 9, 45] + horizon * np.array([59, 97, 154])
    radius = np.hypot(x - 1138, y - 389)
    sky += np.exp(-radius / 119)[..., None] * np.array([255, 44, 12])
    sky += np.exp(-abs(radius - 70) / 11)[..., None] * np.array([50, 26, 30])
    image = rgb(sky)
    draw = ImageDraw.Draw(image)
    for _ in range(1050):
        draw.point((rng.randrange(w), rng.randrange(460)), fill=rng.choice(["#9cc6ff", "#735aaa"]))
    draw.ellipse((1068, 319, 1208, 459), fill="#261849", outline="#ff9b68", width=3)
    draw.arc((1069, 320, 1207, 458), 187, 318, "#fff9cd", 6)
    draw.arc((1057, 308, 1219, 470), 224, 349, "#ff8874", 1)
    for layer, body in enumerate(["#634b8c", "#373269", "#181845", "#101331"]):
        left = 0
        while left < w:
            width = rng.randrange(9, 31) + 5 * layer
            height = rng.randrange(12, 64) + int(min(1, abs(left - 1040) / 460) * rng.randrange(120))
            top = 506 + layer * 10 - height
            draw.rectangle((left, top, left + width, h), body)
            col = rng.choice(["#27cbf3", "#fe4e99", "#8e56ff", "#ffa049"])
            if rng.random() < .5:
                draw.line((left + 3, top, left + 3, top - 19), body, 2)
                draw.point((left + 3, top - 19), "#ff4475")
                draw.line((left + 1, top, left + width - 3, top), col)
            if layer >= 2:
                for i in range(left + 3, left + width - 4, 5):
                    for j in range(top + 5, 610, 7):
                        if rng.random() < .28:
                            draw.line((i, j, i + 1, j), rng.choice([col, "#615ca2", "#7cadd3"]))
            left += width + rng.randrange(0, 8)
    haze = np.exp(-abs(y - 518) / 42)[..., None] * np.array([36, 68, 98])
    rgb(np.asarray(image) + haze).save(TEX / "eclipse.png")


def asphalt():
    # One 13.6 x 24 m road tile. Rain streaks scatter the light from the
    # coloured guard rails. Car lights use separate, moving transparent decals.
    rng = np.random.default_rng(94)
    y, x = np.mgrid[:1024, :512].astype("f")
    x = (x - 256) * (13.6 / 512)
    grit = rng.normal(0, 1, x.shape)
    water = np.clip(.82 + rng.normal(0, .28, (1024, 1)) + .13 * grit, .08, 1.5)
    road = [25, 33, 59] + grit[..., None] * [3, 4, 6]
    for side, light in ((-1, [0, 104, 144]), (1, [165, 5, 86])):
        band = np.exp(-abs(x - side * 5.95 + .18 * grit) / .9)
        road += (water * band)[..., None] * light
    sheen = (1 + np.cos(y * np.pi / 256)) * np.exp(-abs(x + .6) / 2.5)
    road += (water * sheen)[..., None] * [12, 20, 38]
    road[(abs(abs(x) - 2.1) < .085) & (y % 256 < 100)] = [186, 218, 249]
    road[abs(abs(x) - 6.15) < .08] = [251, 172, 77]
    road[(abs(x) > 6.34) & ((x * 40 + y) % 64 < 24)] = [99, 98, 137]
    road[y % 512 < 4] *= .58
    rgb(road).save(TEX / "rainway.png")
    v, u = np.mgrid[-1:1:256j, -1:1:128j]
    alpha = np.clip((1 - (abs(u)**4 + abs(v)**4)) * 1.65, 0, 1)
    ripple = rng.uniform(.52, 1, (256, 1)) + rng.uniform(-.09, .09, u.shape)
    red = ripple * np.exp(-((abs(u) - .41) / .22)**2 - ((v - .36) / .44)**2)
    glow = np.exp(-((v + .05) / .75)**4 - (abs(u) / .64)**8)
    light = red[..., None] * [222, 14, 63] + glow[..., None] * [0, 5, 16]
    rgb(np.dstack((light, alpha * np.clip(.9*glow + red*.78, 0, .96)*255))).save(TEX / "tail.png")


def facade():
    rng = random.Random(159)
    image = Image.new("RGB", (256, 512), "#101334")
    d = ImageDraw.Draw(image)
    for x in range(5, 250, 12):
        for y in range(8, 505, 10):
            shade = rng.choice(["#293562", "#213058", "#17416e", "#3d4f91", "#2d2766"])
            if rng.random() < .12:
                shade = rng.choice(["#88eaff", "#fd7f79", "#5fc1fb", "#6961ce"])
            d.rectangle((x, y, x + 6, y + 3), shade)
    for y in (0, 100, 300, 310):
        d.rectangle((0, y, 255, y + 2), "#4794dc")
    d.rectangle((225, 0, 230, 511), "#8227de")
    d.line((227, 0, 227, 511), "#ff9cec", 2)
    rgb(np.asarray(image) + .32 * np.asarray(image.filter(ImageFilter.GaussianBlur(5)))).save(TEX / "glass.png")


def scene():
    materials, nodes = [], []

    def surface(name, tint, image=None, **extra):
        material = dict(name=name, base_color=[*tint, 1], shading="unlit", **extra)
        if image:
            material["textures"] = {"base_color": "textures/" + image + ".png"}
        materials.append(material)

    def node(name, pos=(0, 0, 0), scale=(1, 1, 1), angles=(0, 0, 0), *, parent=None,
             shape=None, material=None, model=None, **components):
        t = {"position": pos}
        if scale != (1, 1, 1):
            t["scale"] = scale
        if angles != (0, 0, 0):
            t["euler"] = angles
        item = dict(name=name, transform=t)
        if parent:
            item["parent"] = parent
        if model:
            item["mesh"] = {"model": "models/" + model + ".glb"}
        if shape:
            item.update(mesh={"kind": shape, "size": 1}, material=material)
        if components:
            item["components"] = components
        nodes.append(item)

    surface("Sky", [1, 1, 1], "eclipse")
    surface("Road", [.92, .92, 1], "rainway", uv_scale=[1, 10])
    surface("Towers", [.61, .65, .85], "glass")
    surface("Docks", [.38, .76, .72], "glass", uv_scale=[1, 2])
    surface("Hotel", [1.4, .32, .57], "glass", uv_scale=[2, 1])
    surface("Afterglow", [1, 1, 1], "tail", blend="transparent", depth_write=False)
    surface("Girder", [.019, .025, .062])
    surface("Steel", [.064, .071, .14])
    surface("Ice", [.01, 1.6, 2.8])
    surface("Rose", [2.8, .022, .64])
    surface("Amber", [2.5, .54, .07])
    surface("Pearl", [1.3, 1.9, 2.4])
    node("RaceControl", script={"path": "scripts/main.lua", "language": "lua"})
    node("Pursuit", (0, 3.05, 7.15), angles=(-10, 0, 0), camera={"fov": 56, "near": .09, "far": 550})
    node("Moonlight", angles=(-48, 147, 0), light={"type": "directional", "color": [.8, .86, 1, 1], "intensity": 3.2})
    node("Rim", angles=(-23, -40, 0), light={"type": "directional", "color": [1, .24, .46, 1], "intensity": 2.4})
    node("Harbor", (0, 0, -236), (760, 1, 380), (90, 0, 0), shape="plane", material="Sky")
    node("Viaduct", (0, 0, -108), (13.6, 1, 240), shape="plane", material="Road")
    for side, label, tint in ((-1, "West", "Ice"), (1, "East", "Rose")):
        node(label + "Barrier", (side*6.74, .34, -108), (.32, 1.05, 240), shape="box", material="Girder")
        for i, h in enumerate((.21, .85)):
            node(label + "Rail" + str(i), (side*6.56, h, -108), (.08, .075, 240), shape="box", material=tint)

    # Each span has a single animated root. The lamps, building fronts,
    # trusses and reflector posts can be edited independently in Scene.
    rng = random.Random(380)
    for i in range(7):
        root = f"Span{i}"
        node(root, (0, 0, 12 - 32*i))

        def box(tag, pos, size, material, roll=0):
            node(root + tag, pos, size, (0, 0, roll), parent=root, shape="box", material=material)

        for side, suffix, tint in ((-1, "L", "Ice"), (1, "R", "Rose")):
            height = rng.randint(10, 38)
            tower_x = side*rng.randint(24, 42)
            facade_mat = ("Towers", "Docks", "Towers", "Hotel")[(i+side) % 4]
            box("Tower" + suffix, (tower_x, height/2-13, -8), (14, height+26, 18), facade_mat)
            if i % 2 == 1:
                box("Crown" + suffix, (tower_x, height+.2, -8), (14.2, .37, 18.2), tint)
                box("Spire" + suffix, (tower_x, height+3, -8), (.38, 6, .38), "Steel")
                box("Beacon" + suffix, (tower_x, height+6, -8), (.55, .65, .55), "Amber")
            box("Mast" + suffix, (side*7.02, 3.6, 0), (.23, 7.8, .35), "Steel")
            box("Lamp" + suffix, (side*6.87, 4.4, .2), (.11, 5.9, .13), tint)
            box("Arm" + suffix, (side*6.15, 7.7, 0), (2.35, .16, .3), "Pearl", -side*14)
            for j in range(1, 4):
                box(f"Stud{suffix}{j}", (side*6.49, .58, -8*j), (.1, .16, .88), "Amber")
            if i in (1, 4):
                box("Arch" + suffix, (side*5.37, 8.1, 0), (.8, 7.2, 1.3), "Girder", side*31)
                box("Arc" + suffix, (side*5.11, 8., .68), (.14, 6.7, .1), tint, side*31)
        if i in (1, 4):
            box("Bridge", (0, 11.1, 0), (7.9, .76, 1.3), "Steel")
            for j in range(-2, 3):
                box("Signal" + str(j+2), (1.4*j, 11.1, .68), (.89, .23, .09), "Pearl" if j == 0 else "Ice")

    def vehicle(name, model, x, z, width, length):
        hero = model == "apex"
        node(name, (x, 0, z), model=model,
             rigidbody={"type": "dynamic" if hero else "kinematic", "use_gravity": False, "allow_sleep": False},
             collider={"shape": "box", "center": [0, .65, 0], "half_extents": [width/2, .6, length/2],
                       "is_trigger": hero, "debug_draw": False})
        node(name + "Lights", (0, .018, .59), (3.6, 1, 7.5), parent=name, shape="plane", material="Afterglow")

    vehicle("Pilot", "apex", 0, 0, 1.92, 4.18)
    for i, (lane, dist) in enumerate(((-1, 18), (1, 34), (0, 66), (1, 109), (-1, 116), (0, 162), (-1, 178))):
        van = i in (1, 4)
        vehicle(f"Traffic{i}", "transit" if van else "comet", lane * 4.2, -dist, 2.02 if van else 1.86, 4.7 if van else 4.16)
    for clip, volume in (("drive", -5), ("motor", -14), ("surge", -8), ("pass", -6), ("impact", -5)):
        node(clip.title(), audio_player=dict(stream=f"audio/{clip}.wav", loop=clip in ("drive", "motor"),
                                             autoplay=False, volume_db=volume))
    render = dict(tonemap="aces", exposure=1.04, saturation=1.1, vignette=.22, shading="pbr",
                  ambient=[.51, .51, .87, 1], ambient_intensity=.42, skybox=False, ibl=False,
                  shadows=False, fg_shadows=False, ssao=False, framegraph=True, bloom=True,
                  bloom_intensity=.27, bloom_threshold=.68)
    # One addressable node per line keeps the checked-in scene reviewable.
    def records(items):
        return ",\n    ".join(json.dumps(item, separators=(", ", ": ")) for item in items)

    path = ROOT / "scenes/main.scene.json"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text('{\n  "name": "Ion Overpass",\n  "render": ' + json.dumps(render) +
                    ',\n  "materials": [\n    ' + records(materials) + '\n  ],\n  "entities": [\n    ' +
                    records(nodes) + '\n  ]\n}\n', encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scene", action="store_true", help="also replace the editable scene with the authored layout")
    args = parser.parse_args()
    TEX.mkdir(parents=True, exist_ok=True)
    skyline()
    asphalt()
    facade()
    if args.scene:
        scene()
