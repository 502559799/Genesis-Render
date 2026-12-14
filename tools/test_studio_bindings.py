"""Exercise generated bindings, including an interrupted pre-fix Editor session."""

import json
import os
import unittest
from unittest.mock import patch

from genesis_cli import strip_lua_comments_and_strings
from genesis_mcp_server import GenesisMcpServer
import studio_agent as agent
import studio_bindings as bindings
import studio_revision as rev
from studio_checks import playtest_actions
import test_studio_resume as fixture


UI = "scripts/lib/ui.lua"
DRAG = dict(type="drag", x=20, y=10, to_x=100, to_y=90, frames=5)
SCHEMA = dict(globals={"input": "Input"}, types={
    "Input": dict(methods=[dict(name=method, signature="(int) -> bool")
                           for method in ("button", "mousePressed", "mouseReleased")]),
    "AudioStreamPlayer": dict(properties=[dict(name="position", readonly=True), dict(name="playing")],
                              methods=[dict(name="play", signature="(any) -> void"), dict(name="stop")]),
})
SCENE = json.dumps(dict(entities=[dict(name="Sound", components=dict(AudioStreamPlayer=dict(
    stream_path="audio/star.wav", volume_db=-4, autoplay=True, loop=False)))]))
LUA = """local held = input:mouseButtonDown(0)
local sound = world:find("Sound")
local player = sound:get('AudioStreamPlayer')
if player then
  player.playing=false
  player.position=0
  player.playing=true
end
return held
"""


class BindingTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.project = self.f.work / "project"

        def tool(name, args):
            if name == "genesis_get_api_schema":
                return dict(ok=True, schema=SCHEMA)
            return self.f.tool(name, args)

        self.f.server.call_tool.side_effect = tool
        self.api = agent.api_reference(self.f.server)

    def test_preserve_names_readonly_and_methods_without_signatures(self):
        self.assertEqual(self.api["types"]["Input"]["methods"],
                         ["button(int) -> bool", "mousePressed(int) -> bool", "mouseReleased(int) -> bool"])
        audio = self.api["types"]["AudioStreamPlayer"]
        self.assertEqual(audio["properties"], ["position", "playing"])
        self.assertEqual(audio["readonly"], ["position"])
        self.assertEqual(audio["methods"], ["play(any) -> void", "stop"])

    def test_correct_only_global_calls_and_typed_audio_restarts(self):
        hidden = """-- input:mouseButtonDown(0)
local s = "-- input:mouseDown(0)"
local t = [=[input:mouseDown(0)]=]
--[==[ input:mouseButtonDown(0)
]==]
some.input:mouseDown(0)
other.position=0
"""
        masked = strip_lua_comments_and_strings(hidden)
        self.assertEqual(len(masked), len(hidden))
        self.assertEqual(masked.count("\n"), hidden.count("\n"))
        self.assertEqual(masked.count("mouseDown"), 1)
        fixed = bindings.correct(UI, hidden + LUA, self.api, set())
        self.assertTrue(fixed.startswith(hidden))
        self.assertIn("input:button(0)", fixed)
        self.assertIn("player:play(0)", fixed)
        self.assertNotIn("player.position", fixed)
        self.assertEqual(bindings.correct(UI, fixed, self.api, set()), fixed)
        for text in ("local input = device\ninput:mouseDown(0)", "function foo(input) input:mouseDown(0) end",
                     "input:mouseDown(9)", "input:mousePressed(0)", "[==[" + LUA + "]==]",
                     LUA.replace("AudioStreamPlayer", "Transform").replace("mouseButtonDown", "button")):
            self.assertEqual(bindings.correct(UI, text, self.api, set()), text)

    def test_audio_conflicts_and_unsafe_paths_do_not_write_partial_edits(self):
        for scene in (SCENE.replace("star.wav", "../star.wav"),
                      SCENE.replace('"stream_path"', '"stream": "audio/other.wav", "stream_path"'),
                      SCENE.replace('"AudioStreamPlayer"', '"audio_player": {}, "AudioStreamPlayer"')):
            with self.assertRaises(ValueError):
                agent.update_files(self.project, dict(edits=[dict(path=UI, content=LUA),
                                                           dict(path=rev.SCENE, content=scene)]), api=self.api)
            self.assertFalse((self.project / UI).exists())

    def legacy(self):
        self.f.request.update(visual_review=True)
        self.assertTrue(self.f.worker(fixture.PLAN, fixture.DISCONNECT)["resumable"])
        cp = self.f.work / "resume.json"
        record = json.loads(cp.read_text())
        draft = record["draft"]
        draft.update(repairs=2, extra=[UI, rev.SCENE, UI], actions=[DRAG])
        draft["task"]["api"]["types"]["Input"]["methods"] = ["(int) -> bool"] * 3
        draft["task"]["diagnostic"] = ("genesis_validate_project: [UNKNOWN_API] ui.lua:1: "
                                       "'input:mouseButtonDown' does not exist on reflected type 'Input'")
        (self.project / rev.MAIN).write_text("local ui = require('lib.ui')\nscore = 0\n")
        (self.project / UI).write_text(LUA)
        (self.project / rev.SCENE).write_text(SCENE)
        record["files"] = rev.snapshot(self.project)
        cp.write_text(rev.dump(record))
        return cp

    def test_interrupted_draft_is_verified_without_model_or_screenshot_upload(self):
        self.legacy()
        before = rev.digest(self.project / "audio/star.wav")
        with patch("studio_providers.quote", side_effect=AssertionError):
            result = self.f.worker(resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertFalse(self.f.models or self.f.root.exists())
        self.assertEqual(self.f.played, [[DRAG], [DRAG]])
        self.assertIn("No screenshot was sent", result["quality"])
        self.assertIn("input:button(0)", result["diff"])
        self.assertIn("player:play(0)", result["diff"])
        components = json.loads((self.project / rev.SCENE).read_text())["entities"][0]["components"]
        self.assertEqual(components, dict(audio_player=dict(stream="audio/star.wav", volume_db=-4,
                                                          autoplay=True, loop=False)))
        self.assertEqual(self.f.tools.count("genesis_generate_audio"), 1)
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        self.assertEqual(rev.digest(self.f.root / "audio/star.wav"), before)

    def test_failure_after_local_correction_keeps_the_checkpoint(self):
        cp = self.legacy()
        tool = self.f.server.call_tool.side_effect

        def fail(name, args):
            if name == "genesis_validate_project":
                return dict(ok=False, error="another problem")
            return tool(name, args)

        self.f.server.call_tool.side_effect = fail
        result = self.f.worker(resume=True)
        self.assertTrue(result["resumable"], result)
        self.assertFalse(self.f.models)
        self.assertIn("another problem", result["text"])
        self.assertEqual(json.loads(cp.read_text())["draft"]["task"]["api"], self.api)
        self.assertIn("input:button(0)", (self.project / UI).read_text())

    def test_local_fix_cannot_override_draft_conflict(self):
        self.legacy()
        (self.project / UI).write_text("-- manual change")
        self.assertIn("Draft changed", self.f.worker(resume=True)["text"])
        self.assertFalse(self.f.models)
        self.assertEqual((self.project / UI).read_text(), "-- manual change")

    def test_drag_coordinates_duration_and_release_budget(self):
        self.assertEqual(playtest_actions([dict(DRAG, to_x="100.0")], "custom"), [DRAG])
        for fields in (dict(to_x=640), dict(to_y=-1), dict(button=3), dict(frames=1), dict(to_y=None)):
            with self.assertRaises(ValueError):
                playtest_actions([dict(DRAG, **fields)], "custom")
        with self.assertRaises(ValueError):
            playtest_actions([dict(DRAG, frames=180)] * 2, "custom")

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "requires the real Player")
    @patch.object(agent, "report")
    def test_generated_drag_samples_and_release_in_project_and_package(self, report):
        server = GenesisMcpServer()
        self.addCleanup(server.shutdown)
        request = dict(self.f.request, backend=os.environ["GENESIS_STUDIO_GPU"], benchmark=False)
        tick = """local me = entity(id)
    if input:mouseButtonDown(0) then state.score = state.score + input.mouse.x end
    if input:mouseReleased(0) then state.score = state.score + 1000 end"""
        answers = [dict(archetype="3d_physics_arcade", design="Track a drag"),
                   dict(summary="Drag", actions=[DRAG], edits=[
                       dict(path=rev.MAIN, old="local me = entity(id)", new=tick)])]
        with patch.object(agent, "ask", side_effect=answers) as ask:
            review = agent.prepare(request, self.f.root, self.f.work, server)
        self.assertEqual(ask.call_count, 2)
        # 20 + 40 + 60 + 80 + 100 while held, then exactly one release edge.
        self.assertEqual(json.loads(review["test"])["after"]["score"], 1300)
        self.assertFalse(server.sessions or self.f.root.exists())
