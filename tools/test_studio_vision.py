"""Offline Vision contracts. All Player, device and model interactions are fixtures."""

import json
import unittest

import studio_revision as rev
import studio_vision as vision
from studio_checks import playtest_actions
import test_studio_resume as fixture


def reflected(fields, *methods):
    return dict(properties=[dict(name=key, type=value, readonly=True) for key, value in fields.items()],
                methods=[dict(name=key, signature=sig) for key, sig in methods])


def schema():
    return dict(globals={}, types={
        "CameraCapture": reflected(dict(live="bool", status="string")),
        "FaceTracker": reflected(dict(tracked="bool", puckering="bool", mouth_position="vec3", face_direction="vec3"),
                                 ("blendshape", "(string) -> any"), ("landmark", "(int) -> any")),
        "HandTracker": reflected(dict(tracked="bool", gesture="string", pinch="float", index_tip="vec3")),
    })


PROMPT = "摄像头实时背景，嘟嘴控制发射。点击开始加一分。"
PLAN = dict(archetype="2d_arcade", design="使用真实视频输入，丢失时暂停", assets=[])
SCENE = dict(entities=[
    dict(name="Input", components=dict(camera_capture=dict(background=True), face_tracker=dict(source=""))),
    dict(name="Controller", components=dict(script=dict(path=rev.MAIN))),
])
LUA = """
local node=world:find("Input")
local cam=node:get("CameraCapture")
local face=node:get('FaceTracker')
if not cam.live and cam.status ~= 'replay' then return cam.status end
if face.tracked and face.puckering then fire(face.mouth_position, face.face_direction) end
"""
ACTIONS = [dict(type="click_button", id="start"), dict(type="wait", frames=10)]
FACE = dict(type="vision_face", tracked=True, x=.35, y=.5, pucker=.9, frames=3)


def game(lua=LUA, scene=SCENE):
    return dict(summary="Live camera verified!", actions=ACTIONS, edits=[
        dict(path=rev.SCENE, content=json.dumps(scene)), dict(path=rev.MAIN, content=lua)])


class VisionTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.f.request.update(prompt=PROMPT, visual_review=True)
        self.schema = schema()
        self.status = "offline"

        def tool(name, args):
            if name == "genesis_get_api_schema":
                self.f.tools.append(name)
                return dict(ok=True, schema=self.schema)
            if name == "genesis_playtest_open":
                self.assertIs(args["headless"], True)
                self.assertNotIn("camera", args)
            result = self.f.tool(name, args)
            if name == "genesis_playtest_inspect":
                result["vision"] = dict(status=self.status, live=self.status == "live")
            return result

        self.f.server.call_tool.side_effect = tool

    def test_intent_not_archetype_or_virtual_camera(self):
        for text in ("第三人称相机跟随，支持触屏手势控制", "不要用摄像头，键盘操作", "a 3D orbit camera", "no webcam"):
            self.assertEqual(vision.required(text), [], text)
        self.assertEqual(vision.required("use a live camera feed"), ["CameraCapture"])
        self.assertEqual(vision.required("hand tracking"), ["CameraCapture", "HandTracker"])
        self.assertEqual(vision.required("识别嘟嘴和手势控制"), list(vision.COMPONENTS))
        self.assertEqual(vision.required("pinch", ["HandTracker"]), ["CameraCapture", "HandTracker"])

    def test_old_player_fails_before_model_or_assets(self):
        self.schema["types"] = {}
        result = self.f.worker()
        self.assertIn("CameraCapture", result["text"])
        self.assertIn("FaceTracker", result["text"])
        self.assertIn("Keyboard", result["text"])
        self.assertFalse(self.f.models or self.f.root.exists())
        self.assertEqual(self.f.tools, ["genesis_get_api_schema"])

    def test_plan_declared_missing_capability_stops_before_scaffold(self):
        del self.schema["types"]["HandTracker"]
        result = self.f.worker(dict(PLAN, vision=["HandTracker"]), prompt="抓取手指关节坐标")
        self.assertIn("HandTracker", result["text"])
        self.assertEqual(self.f.tools, ["genesis_get_api_schema"])
        self.assertEqual(len(self.f.models), 1)

    def test_manual_sources_survive_resume_and_reverify_without_image_upload(self):
        self.f.request["assembly_review"] = True
        checks = [dict(source=i, acceptance=text, check=dict(field="score", op="increase"))
                  for i, text in enumerate(("显示背景", "发射", "点击开始"), 1)]
        brief = dict(fixture.BRIEF, requirements=checks)
        review = self.f.worker(dict(PLAN, brief=brief), review_design=True)
        self.assertIn("R1 (#1) [manual]", review["design_review"])
        self.assertIn("R2 (#2) [manual]", review["design_review"])
        self.assertIn("R3 (#3) [score increase]", review["design_review"])
        task = json.loads(self.f.models[0]["user"])
        self.assertEqual(task["vision"], ["CameraCapture", "FaceTracker"])
        self.assertEqual(task["vision_api"]["FaceTracker"]["methods"], ["blendshape(string) -> any", "landmark(int) -> any"])
        self.assertIn("puckering", task["vision_api"]["FaceTracker"]["readonly"])
        self.schema["types"]["FaceTracker"]["methods"].pop()
        failed = self.f.worker(resume=True, accept_design=True)
        self.assertTrue(failed["resumable"])
        self.assertIn("FaceTracker:landmark", failed["text"])
        self.assertFalse(self.f.models)
        self.schema = schema()
        result = self.f.worker(game(), resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(self.f.models), 1)
        model = self.f.models[0]
        self.assertNotIn("image_png", model)
        for token in ("camera_capture", "face_tracker", "hand_tracker", "face.puckering is boolean",
                      "face.mouth_position", "face.face_direction", "aspect-filled", "blendshape('mouthPucker')",
                      "landmark(index)", "cam.status", "cam.live", "NO camera"):
            self.assertIn(token, model["system"])
        self.assertEqual(self.f.played, [ACTIONS, ACTIONS])
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        second = self.f.work.parent / "second"
        second.mkdir()
        replay = self.f.worker(op="verify", new=False, work=str(second))
        self.assertFalse(self.f.models)
        for item in (result, replay):
            self.assertNotIn("Live camera verified!", item["summary"])
            self.assertIn("NOT verified", item["summary"])
            self.assertIn("Manual review required", item["quality"])
            data = json.loads(item["test"])
            self.assertEqual(data["snapshot_checks"], ["R3"])
            self.assertEqual(data["manual_checks"], ["R1", "R2"])
            self.assertIs(data["vision"]["live_verified"], False)
            self.assertTrue(data["vision"]["manual_review_required"])
            self.assertNotIn("visual_review", data)

    def test_keyboard_substitution_and_unlinked_code_need_repair(self):
        fake = game("if input:keyPressed('space') then fire() end")
        fake["edits"].append(dict(path="scripts/lib/unused.lua", content=LUA))
        result = self.f.worker(PLAN, fixture.edit("0", "1", actions=fixture.ACTIONS), fake, game())
        self.assertEqual(result["kind"], "ready", result)
        diagnostics = [json.loads(m["user"])["diagnostic"] for m in self.f.models[2:]]
        self.assertIn("camera_capture", diagnostics[0])
        self.assertIn("CameraCapture", diagnostics[1])
        self.assertEqual(self.f.played, [ACTIONS, ACTIONS])

    def test_face_replay_is_bounded_data_not_an_image_or_a_command(self):
        names = vision.required(PROMPT)
        lost = dict(type="vision_face", tracked=False, frames=2)
        self.assertEqual(playtest_actions([FACE, lost], "custom", vision=names), [FACE, lost])
        with self.assertRaises(ValueError):
            playtest_actions([FACE], "2d_arcade")
        for action in (dict(FACE, x=True), dict(FACE, y=-1), dict(FACE, pucker=float("nan")),
                       dict(FACE, frames=181), dict(FACE, tracked=1), dict(FACE, image_png="private"),
                       dict(FACE, type="bridge"), dict(lost, pucker=.8)):
            with self.subTest(action=action), self.assertRaises(ValueError):
                playtest_actions([action], "custom", vision=names)

    def test_synthetic_confirmation_is_technical_only(self):
        self.status = "replay"
        actions = [ACTIONS[0], dict(FACE, pucker=0), FACE]
        result = self.f.worker(PLAN, dict(game(), actions=actions))
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn("vision_face", self.f.models[-1]["system"])
        self.assertEqual(self.f.played, [actions, actions])
        data = json.loads(result["test"])["vision"]
        self.assertTrue(data["synthetic_face_replay"])
        self.assertFalse(data["live_verified"])
        self.assertIn("no real detector tested", result["quality"])

    def test_unconfirmed_sample_and_live_camera_are_not_published(self):
        result = self.f.worker(PLAN, dict(game(), actions=[FACE]), fixture.DISCONNECT)
        self.assertIn("did not confirm", json.loads(self.f.models[-1]["user"])["diagnostic"])
        self.assertTrue(result["resumable"])
        self.status = "live"
        result = self.f.worker(game(LUA + "\nreturn 1"), resume=True)
        self.assertIn("Unexpected live camera", result["text"])
        self.assertNotIn("genesis_playtest_capture", self.f.tools)
        self.assertEqual(self.f.tools.count("genesis_playtest_close"), 2)
        self.assertFalse((self.f.work / "review.json").exists())

    def test_ignored_strings_comments_sources_and_inert_trackers(self):
        names = vision.required(PROMPT)
        for code in ("--[=[" + LUA + "]=]", "local fake = [[" + LUA + "]]",
                     LUA.replace("face.puckering", "input:keyPressed('space')"),
                     LUA.replace("face.tracked", "true"), LUA.replace("cam.live", "false")):
            with self.subTest(code=code), self.assertRaises(ValueError):
                vision.check_bindings(SCENE, [code], names, PROMPT)
        for cfg in (dict(source="Wrong"), dict(enabled=False)):
            scene = dict(entities=[dict(name="Input", components=dict(camera_capture={}, face_tracker=cfg))])
            with self.assertRaisesRegex(ValueError, "source|face_tracker"):
                vision.check_bindings(scene, [LUA], names, PROMPT)

    def test_requested_position_direction_and_blendshape_must_be_read(self):
        prompt = "摄像头追踪嘴的位置、脸的朝向和嘟嘴"
        names = vision.required(prompt)
        code = LUA.replace("face.puckering", "(face:blendshape('mouthPucker') or 0) > .5")
        vision.check_bindings(SCENE, [code], names, prompt)
        for member in ("mouth_position", "face_direction", "mouthPucker"):
            with self.subTest(member=member), self.assertRaises(ValueError):
                vision.check_bindings(SCENE, [code.replace(member, "other")], names, prompt)

    def test_hand_only_does_not_require_face_api(self):
        del self.schema["types"]["FaceTracker"]
        scene = json.loads(json.dumps(SCENE))
        scene["entities"][0]["components"] = dict(camera_capture={}, hand_tracker=dict(source="Input"))
        code = LUA.replace("FaceTracker", "HandTracker").replace("face.puckering", "face.pinch > .5")
        code = code.replace("fire(face.mouth_position, face.face_direction)", "grab(face.index_tip)")
        result = self.f.worker(PLAN, game(code, scene), prompt="用手势识别抓取物品")
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(json.loads(result["test"])["vision"]["components"], ["CameraCapture", "HandTracker"])


if __name__ == "__main__":
    unittest.main()
