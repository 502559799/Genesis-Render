"""Offline drift checks against the actual Scene writers, Lua bindings and UI assets."""

import json
from pathlib import Path
import re
import shutil
import subprocess
import unittest

from studio_component_schema import reference


ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "src/genesis"


def source(name):
    return (ENGINE / name).read_text(encoding="utf-8")


def asset(name):
    return json.loads((ROOT / "assets" / name).read_text(encoding="utf-8"))


def json_keys(initializer):
    return set(re.findall(r'\{\s*"(\w+)"\s*,', initializer))


class SceneSchemaTest(unittest.TestCase):
    def setUp(self):
        self.full = reference()
        self.components = self.full["components"]
        self.compact = reference(compact=True)

    def test_json_size_and_independent_calls(self):
        for data in (self.full, self.compact):
            self.assertEqual(json.loads(json.dumps(data, allow_nan=False)), data)
        self.assertLessEqual(len(json.dumps(self.compact, ensure_ascii=False).encode()), 6 * 1024)
        self.assertEqual(self.compact["components"].keys(), self.components.keys())
        for key, fields in self.compact["components"].items():
            self.assertTrue(fields)
            self.assertEqual(fields, {field: self.components[key][field] for field in fields})
        for key in ("ui_layout", "ui_widget"):
            self.assertEqual(self.compact["components"][key], self.components[key])
        self.assertEqual(self.compact["lua"], self.full["lua"])
        self.compact["components"]["ui_layout"].clear()
        self.full["examples"]["scene"]["entities"].clear()
        self.assertEqual(reference()["components"], self.components)
        self.assertEqual(reference(True)["examples"]["scene"], self.compact["examples"]["scene"])

    def test_canonical_keys_and_inline_fields(self):
        loader = source("scene/scene_loader.cpp")
        reader, writer = loader.split("Json serializeEntityToJson(")
        reader += source("scene/vision_json.hpp")
        writer = writer.split("bool validatePipelineForSave(")[0]
        self.assertEqual(set(re.findall(r'comps\["(\w+)"\]', writer)), self.components.keys())
        self.assertEqual(set(re.findall(r'\bej\["(\w+)"\]', writer)), self.full["entity"].keys())
        for key in self.components:
            self.assertIn(f'"{key}"', reader)
        for key in ("mesh", "transform"):
            for field in self.full["entity"][key]:
                self.assertIn(f'"{field}"', reader)

        # Ordinary components use inline JSON; media and script use temporary objects.
        inline = re.findall(r'comps\["(\w+)"\]\s*=\s*Json\s*(\{[^;]+);', writer)
        for key, fields in inline:
            self.assertEqual(json_keys(fields), self.components[key].keys(), key)
        for key, fields in (("sprite", "sj"), ("video", "vj")):
            initializer = writer.split(f"Json {fields} = Json")[1].split(";")[0]
            self.assertEqual(json_keys(initializer), self.components[key].keys(), key)
        self.assertEqual(set(re.findall(r'sj\["(\w+)"\]', writer.split("Json sj;")[1])),
                         self.components["script"].keys())
        self.assertEqual(self.components["sprite"]["size"], "number")
        self.assertEqual(self.components["video"]["size"], "number")
        self.assertEqual(self.components["audio_player"]["stream"], "string")
        self.assertIn("animation_player", self.components)

    def test_delegated_fields(self):
        # nlohmann ADL serializers use the corresponding ECS type, not the Lua type.
        delegated = {
            "scene/world_2d_json.cpp": {"Body2D": "physics2d", "TileMap": "tilemap", "Camera2D": "camera2d"},
            "scene/ui_layout_json.cpp": {"UILayout": "ui_layout", "UIWidget": "ui_widget"},
            "scene/vision_json.hpp": {"CameraCapture": "camera_capture", "FaceTracker": "face_tracker",
                                      "HandTracker": "hand_tracker"},
            "scene/terrain_json.hpp": {"Terrain3D": "terrain3d"},
            "scene/nav_json.hpp": {"NavMeshVolume": "nav_mesh", "NavObstacle": "nav_obstacle",
                                   "NavAgent": "nav_agent"},
        }
        for filename, mapping in delegated.items():
            bodies = re.findall(r'void to_json\([^,]+,\s*const (\w+)Component &\w+\)\s*\{([^;]+);',
                                source(filename))
            self.assertEqual(set(dict(bodies)), mapping.keys())
            for cpp_type, body in bodies:
                key = mapping[cpp_type]
                self.assertEqual(json_keys(body), self.components[key].keys(), key)
        skeleton = source("scene/skeleton_json.hpp").split("inline void applySkeletonSettings")[0]
        fields = self.components["skeleton"]
        self.assertEqual(json_keys(skeleton), fields.keys() | fields["ik"].keys())
        particles = source("particles/particle_system.cpp").split("std::string saveEmitterConfig(")[1]
        particles = particles.split("return j.dump")[0]
        self.assertEqual(set(re.findall(r'j\["(\w+)"\]', particles)), self.components["particle_emitter"].keys())
        trails = source("particles/particle_system.cpp").split("std::string saveTrailConfig(")[1]
        trails = trails.split("return t.dump")[0]
        self.assertEqual(set(re.findall(r't\["(\w+)"\]', trails)), self.components["trail_renderer"].keys())
        anim_io = source("animation/animation_io.cpp").split("std::string treeToJson(")[1].split(";")[0]
        anim_keys = json_keys(anim_io) | {"enabled", "graph"}
        self.assertEqual(anim_keys, self.components["animation_tree"].keys())
        bt_io = source("navigation/behavior_tree.cpp").split("std::string btToJson(")[1].split(";")[0]
        bt_keys = json_keys(bt_io) | {"enabled", "active", "tick_interval", "tree"}
        self.assertEqual(bt_keys, self.components["behavior_tree"].keys())

    def test_reflection_and_ui_calls(self):
        bindings = source("reflection/engine_bindings.cpp")
        reflected = set(re.findall(r'register(?:Class|AudioPlayer)<\w+>\("(\w+)"', bindings))
        reflected.update(re.findall(r'kComponentName = "(\w+)"', source("vision/vision_components.hpp")))
        types = self.full["lua_types"]
        self.assertEqual(types.keys(), self.components.keys() | {"mesh", "transform", "prefab"})
        self.assertLessEqual(set(types.values()), reflected)
        self.assertEqual(types["audio_player"], "AudioStreamPlayer")
        self.assertEqual(types["sprite"], "SpriteAnimation")
        for key in ("ui_layout", "ui_widget"):
            block = bindings.split(f'>("{types[key]}",')[1].split("bindComponent<")[0]
            writable = set(re.findall(r'\.(?:property|enumProperty)\("(\w+)"', block))
            expected = self.components[key] if key == "ui_layout" else self.full["ui"]["lua_widget_writable"]
            self.assertEqual(writable, set(expected))
            for field, names in re.findall(r'enumProperty\("(\w+)",\s*names\(\{([^}]+)\}', block):
                self.assertEqual(self.components[key][field].split("|"), re.findall(r'"(\w+)"', names))
        calls = re.findall(r'\{"(ui_\w+|spawn_prefab|prefab_child)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in calls}, self.full["lua"].keys())
        vfx_calls = re.findall(r'\{"(vfx_\w+|spawn_vfx)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in vfx_calls}, self.full["vfx_lua"].keys())
        anim_calls = re.findall(r'\{"(anim_\w+)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in anim_calls}, self.full["anim_lua"].keys())
        nav_bt_calls = re.findall(r'\{"((?:nav|bt)_\w+)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in nav_bt_calls}, self.full["nav_bt_lua"].keys())
        net_calls = re.findall(r'\{"(net_\w+)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in net_calls}, self.full["net_lua"].keys())
        audio_calls = re.findall(r'\{"(audio_\w+)",\s*lua_\w+\}', source("script/script_system.cpp"))
        self.assertEqual({f"genesis.{name}" for name in audio_calls}, self.full["audio_lua"].keys())

    def test_sync_network_ids_and_smoothing(self):
        from genesis_cli import validate_multiplayer_fields

        def errors_for(*configs):
            errors = []
            entities = [dict(components=dict(multiplayer_sync=config)) for config in configs]
            validate_multiplayer_fields(dict(entities=entities), "arena", errors)
            return errors

        first = dict(network_id=1)
        self.assertFalse(errors_for(first, dict(network_id=65535, smooth_ms=0)))
        self.assertTrue(errors_for(first, first))
        for bad in (None, {}, dict(network_id=True), dict(network_id=1.1), dict(network_id=65536),
                    dict(network_id=0), dict(network_id=1, smooth_ms=-1), dict(network_id=1, smooth_ms=501)):
            self.assertTrue(errors_for(bad), bad)
        self.assertTrue(errors_for(*(dict(network_id=i) for i in range(1, 34))))
        errors = []
        validate_multiplayer_fields(asset("scenes/relay_arena.scene.json"), "arena", errors)
        self.assertFalse(errors)

    def test_ui_field_types(self):
        header = source("game/ui_layout.hpp")
        types = {"Math::Vec2": "vec2", "Math::Color": "rgba", "std::string": "string",
                 "float": "number", "int": "int", "bool": "bool"}
        for key in ("ui_layout", "ui_widget"):
            name = self.full["lua_types"][key]
            body = header.split(f"struct {name}Component")[1].split("\n    };")[0]
            fields = {field: types.get(cpp_type) for cpp_type, field in
                      re.findall(r"^\s+([\w:]+)\s+(\w+)\s*[={;]", body, re.M)}
            for field, kind in self.components[key].items():
                if "|" not in kind:
                    self.assertEqual(kind, fields[field], f"{key}.{field}")

    def test_scene_and_prefab_examples(self):
        examples = self.compact["examples"]
        scene = examples["scene"]
        self.assertEqual(scene["version"], 2)
        hud, button, score = scene["entities"]
        self.assertEqual(button["parent"], hud["name"])
        script = examples[hud["components"]["script"]["path"]]
        self.assertIn(f'genesis.ui_clicked("{button["components"]["ui_widget"]["id"]}")', script)
        self.assertEqual(score["parent"], hud["name"])
        self.assertIn(f'genesis.ui_text("{score["components"]["ui_widget"]["id"]}"', script)
        prefab = examples["prefab_instance"]["prefab"]
        template = asset(prefab["source"])
        self.assertEqual(template["prefab_version"], self.compact["prefab_asset"]["prefab_version"])
        root, *children = template["entities"]
        members = {child["name"]: child for child in children if child["parent"] == root["name"]}
        members[""] = root
        for path, patch in prefab["overrides"].items():
            self.assertLessEqual(patch.keys(), members[path]["components"].keys())
        spawn = self.full["examples"]["spawn_lua"]
        self.assertIn(prefab["source"], spawn)
        self.assertEqual(members["Progress"]["components"]["ui_widget"]["kind"], "progress_bar")
        self.assertIn('genesis.prefab_child(root,"Progress")', spawn)

        # Check real authored values, including vectors and the distinction between layout and text align.
        demo = asset("scenes/ui_prefab_studio.scene.json")
        cards = asset("prefabs/stat_card.prefab.json")
        kinds = set()
        for document in (demo, cards, template, scene):
            for entity in document["entities"]:
                components = entity.get("components", {})
                if "ui_widget" in components:
                    self.assertIn("ui_layout", components)
                    kinds.add(components["ui_widget"]["kind"])
                for key in ("ui_widget", "ui_layout"):
                    for field, value in components.get(key, {}).items():
                        kind = self.components[key][field]
                        if "|" in kind:
                            self.assertIn(value, kind.split("|"))
                        elif kind in ("vec2", "rgba"):
                            self.assertEqual(len(value), 2 if kind == "vec2" else 4)
                            self.assertTrue(all(type(x) in (int, float) for x in value))
                        else:
                            self.assertIn(type(value), {"string": (str,), "bool": (bool,), "int": (int,),
                                                       "number": (int, float)}[kind])
        self.assertIn("button", kinds)
        self.assertIn("text_input", kinds)

    @unittest.skipUnless(shutil.which("lua"), "Lua interpreter not installed")
    def test_scene_control_lua(self):
        # Exercise the scene example with one simulated click and no Lua-created UI.
        fixture = """
local display="0"
local pressed=false
genesis={}
function genesis.ui_clicked(id) assert(id=="add"); return pressed end
function genesis.ui_text(name,text) assert(name=="score"); display=text end
do
"""
        checks = """
end
start(1)
tick(0.016,1)
assert(display=="0")
pressed=true
tick(0.016,1)
assert(display=="1")
"""
        script = self.compact["examples"]["scripts/main.lua"]
        subprocess.run(["lua", "-"], input=fixture + script + checks, text=True, check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()
