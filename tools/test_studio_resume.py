"""Offline worker protocol tests. Simulate model and MCP replies except for the CLI seed smoke test."""

import contextlib
import io
import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
import wave
from unittest.mock import Mock, patch

from PIL import Image

import genesis_pack
import studio_agent as agent
import studio_revision as rev


PLAN = dict(archetype="2d_arcade", design="Collect stars.", assets=[dict(kind="sfx", path="audio/star.wav")])
BRIEF = dict(goal="收集星星", loop="移动拾取", controls="D", outcome="拾取加分", visuals="星空",
             assumptions=["每颗一分"], requirements=[
                 dict(source=1, acceptance="得分增加", check=dict(field="score", op="increase")),
                 dict(source=1, acceptance="星星可见", check=None)])
DISCONNECT = dict(error="Model response timed out.", retryable=True)
ACTIONS = [dict(type="press", key="d", frames=5)]
SCENE_EDIT = dict(summary="Runner scene", edits=[dict(path=rev.SCENE, old='"stars"', new='"runner"')])


def edit(old, new, **fields):
    return dict(summary=new, edits=[dict(path=rev.MAIN, old=f"score = {old}", new=f"score = {new}")], **fields)


def init_project(root, archetype="2d_arcade"):
    (root / "scripts/lib").mkdir(parents=True)
    (root / "scenes").mkdir()
    (root / rev.MANIFEST).write_text(rev.dump(dict(archetype=archetype, entry_scene=rev.SCENE)))
    (root / rev.SCENE).write_text('{"entities":[{"name":"stars"}]}')
    (root / rev.MAIN).write_text("score = 0\n")
    (root / "scripts/lib/stars.lua").write_text("return 1\n")
    if archetype == "2d_ui_card":
        (root / rev.MAIN).write_text("local cards = require('lib.cards')\nscore = 0\n")
        (root / "scripts/lib/cards.lua").write_text("return {}\n")
        (root / "scripts/lib/studio.lua").write_text("return { theme='default' }\n")


class StudioResumeTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name) / "user-game"
        self.work = Path(tmp.name) / "worker"
        self.work.mkdir()
        self.request = dict(op="generate", root=str(self.root), work=str(self.work), new=True,
                            template="2d_arcade", prompt="收集星星", backend="metal", benchmark=True, player="fake")
        self.tools = []
        self.played = []
        self.image_widgets = []
        self.server = Mock()
        self.server.call_tool.side_effect = self.tool

    def tool(self, name, args):
        self.tools.append(name)
        if name == "genesis_get_api_schema":
            return dict(ok=True, schema=dict(globals={}, types={}))
        if name == "genesis_init_project":
            init_project(Path(args["dir"]), args["archetype"])
        elif name == "genesis_generate_image":
            image = Image.new("RGBA", (args["width"], args["height"]))
            if args["kind"] == "background":
                image.paste("black", (0, 0, *image.size))
            for i in range(args["frames"]):
                image.paste("white", (i * 64 + 8, 8 + i, i * 64 + 56, 56))
            image.save(args["out_path"])
            return dict(ok=True, provider=args["provider"])
        elif name == "genesis_generate_audio":
            with wave.open(args["out_wav"], "wb") as wav:
                wav.setparams((1, 2, 22050, 0, "NONE", ""))
                wav.writeframes(b"\0\1" * 128)
        elif name == "genesis_validate_project":
            if "broken" in (Path(args["target"]) / rev.MAIN).read_text():
                return dict(ok=False, error="broken gameplay")
        elif name == "genesis_playtest_open":
            return dict(ok=True, session_id="local", snapshot={"score": 0})
        elif name == "genesis_playtest_act":
            self.played.append(args["actions"])
        elif name == "genesis_playtest_inspect":
            widgets = []
            for widget in self.image_widgets:
                with Image.open(self.work / "project" / widget["label"]) as src:
                    u1 = 64 / src.width if src.height == 64 else 1
                widgets.append(dict(widget, uv=[0, 0, u1, 1], tint=[1, 1, 1, 1]))
            return dict(ok=True, snapshot={"score": 1}, screen_sprites=[], logical_size=[640, 360],
                        ui_widgets=widgets)
        elif name == "genesis_playtest_capture":
            image = Image.new("RGB", (640, 360))
            for widget in self.image_widgets:
                with Image.open(self.work / "project" / widget["label"]) as src:
                    cell = src.crop((0, 0, 64, 64)) if src.height == 64 else src
                    cell = cell.convert("RGBA").resize((widget["w"], widget["h"]))
                    image.paste(cell, (widget["x"], widget["y"]), cell)
            image.putpixel((0, 0), (255, 255, 255))
            image.save(args["path"])
            return dict(ok=True, is_blank=False, frame=args.get("frame", 10))
        elif name == "genesis_pack_gpkg":
            root = Path(args["project"])
            files = ((f.relative_to(root).as_posix(), f.read_bytes()) for f in genesis_pack.collect_files(root))
            with contextlib.redirect_stdout(io.StringIO()):
                genesis_pack.write_package(Path(args["output"]), {}, files)
        elif name == "genesis_bench_evaluate":
            return dict(ok=True, score=91, dimensions={"backend_parity": {"passed": True}})
        elif name != "genesis_playtest_close":
            self.fail(name)
        return dict(ok=True)

    def worker(self, *answers, **overrides):
        lines = [dict(self.request, **overrides)]
        lines.extend(a if "error" in a else dict(text=json.dumps(a)) for a in answers)
        pipe = io.StringIO("".join(json.dumps(line) + "\n" for line in lines))
        output = io.StringIO()
        with patch.object(sys, "stdin", pipe), patch.object(agent, "OUTPUT", output), \
                patch.object(agent.os, "environ", {}), patch("genesis_mcp_server.GenesisMcpServer", return_value=self.server):
            agent.run()
        messages = [json.loads(line) for line in output.getvalue().splitlines()]
        self.models = [m for m in messages if m["kind"] == "model"]
        return messages[-1]

    def assert_restored(self, before):
        # The project is identical, but the history pointer now retains a redo.
        current = rev.snapshot(self.root)
        self.assertEqual(current, dict(before, **{rev.UNDO: current[rev.UNDO]}))
        stacks = rev.history(self.root)
        self.assertEqual((len(stacks["undo"]), len(stacks["redo"])), (0, 1))

    def test_review_before_work_and_resume_without_replanning(self):
        result = self.worker(PLAN, dict(PLAN, brief=BRIEF), review_design=True)
        self.assertIn("score increase", result["design_review"])
        self.assertIn("audio/star.wav  preset=coin", result["design_review"])
        self.assertEqual([m["stage"] for m in self.models], ["Game design", "Design repair"])
        self.assertNotIn("genesis_generate_audio", self.tools)
        self.assertFalse(self.root.exists())
        for override in ({}, {"approve_assets": True}, {"accept_design": True, "approve_assets": True},
                         {"accept_design": True, "prompt": "changed"}):
            self.assertEqual(self.worker(resume=True, **override)["kind"], "error")
            self.assertFalse(self.models)
        self.assertTrue(self.worker(DISCONNECT, resume=True, accept_design=True)["resumable"])
        first = self.models[0]
        self.assertEqual(json.loads(first["user"])["brief"], BRIEF)
        self.assertEqual(self.worker(resume=True, accept_design=True)["kind"], "error")
        result = self.worker(edit("0", '1\naudio:playFile("audio/star.wav", -8)', actions=ACTIONS), resume=True)
        self.assertEqual(self.models, [first])
        self.assertIn("audio/star.wav", result["assembly"])
        self.assertEqual(self.tools.count("genesis_generate_audio"), 1)
        self.assertEqual(json.loads(result["test"])["snapshot_checks"], ["R1"])
        self.assertEqual(json.loads(result["test"])["manual_checks"], ["R2"])
        self.assertIn("#1  收集星星", result["criteria"])
        self.assertIn("星星可见", result["criteria"])
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        self.assertIn("score increase", (self.root / "GAME_DESIGN.md").read_text())
        self.assertEqual(json.loads((self.root / rev.CHAT).read_text())[-1]["brief"], BRIEF)

    def test_manual_only_review_identifies_sprites_and_model_parts(self):
        self.request.update(external_3d=True)
        manual = dict(BRIEF, requirements=BRIEF["requirements"][1:])
        plan = dict(PLAN, brief=manual, assets=[
            dict(kind="sprite", path="star.png", role="target", frames=4),
            dict(kind="model", path="gate.glb", parts=["gate"], anchor="GatePivot", prompt="Star gate")])
        review = self.worker(plan, review_design=True)["design_review"]
        self.assertIn("All criteria are manual", review)
        self.assertIn("role=target frames=4", review)
        self.assertIn("parts=['gate'] anchor=GatePivot", review)
        self.assertNotIn("genesis_generate_image", self.tools)

    def test_failed_requirement_repaired_not_silently_dropped(self):
        self.worker(dict(PLAN, brief=BRIEF, assets=[]), review_design=True)
        def stalled(name, args):
            result = self.tool(name, args)
            if name == "genesis_playtest_inspect" and len(self.played) == 1:
                result["snapshot"] = {"clock": 1, "score": 0}
            return result
        self.server.call_tool.side_effect = stalled
        result = self.worker(edit("0", "1", actions=ACTIONS), edit("1", "2", actions=ACTIONS),
                             resume=True, accept_design=True)
        self.assertEqual(result["kind"], "ready", result)
        repair = json.loads(self.models[-1]["user"])
        self.assertIn("R1 failed", repair["diagnostic"])
        self.assertEqual(repair["brief"], BRIEF)
        self.assertEqual(self.tools.count("genesis_pack_gpkg"), 1)

    def test_design_confirmation_never_approves_paid_assets(self):
        self.request.update(image_provider="external")
        plan = dict(PLAN, brief=BRIEF, assets=[dict(kind="background", path="sky.png")])
        calls = {"textures/sky.png": dict(capability="fixture", max_credits=10)}
        with patch("studio_providers.quote", return_value=dict(text="10 credits", fingerprint="cli", calls=calls)) as quote:
            self.assertIn("External", self.worker(plan, review_design=True)["design_review"])
            quote.assert_not_called()
            result = self.worker(resume=True, accept_design=True)
            self.assertIn("10 credits", result["approval"])
            self.assertEqual(self.models, [])
            self.assertNotIn("genesis_generate_image", self.tools)
            self.assertEqual(self.worker(resume=True, accept_design=True)["kind"], "error")

    def test_invalid_review_stops_before_scaffold_or_assets(self):
        self.request["prompt"] = "收集星星。不要敌人。"
        plan = dict(PLAN, brief=BRIEF)
        result = self.worker(plan, plan, review_design=True)
        self.assertIn("Missing acceptance", result["text"])
        self.assertEqual(self.tools, ["genesis_get_api_schema"])
        self.assertFalse((self.work / "resume.json").exists())

    def test_second_request_explicit_resume_only(self):
        result = self.worker(PLAN, DISCONNECT)
        self.assertEqual(result, dict(kind="error", text="Gameplay generation: Model response timed out.", resumable=True))
        self.assertEqual([m["stage"] for m in self.models], ["Game design", "Gameplay generation"])
        failed = self.models[-1]
        self.assertEqual(json.loads(failed["user"])["generated_assets"], ["audio/star.wav"])
        self.assertFalse(self.root.exists())
        self.assertFalse((self.work / "review.json").exists())
        self.assertEqual(self.worker()["kind"], "error")
        self.assertFalse(self.models)
        self.assertTrue(self.worker(DISCONNECT, resume=True)["resumable"])
        self.assertEqual(self.models, [failed])
        result = self.worker(edit("0", "1", actions=ACTIONS), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.models, [failed])
        for tool in ("genesis_get_api_schema", "genesis_init_project", "genesis_generate_audio",
                     "genesis_validate_project", "genesis_pack_gpkg", "genesis_bench_evaluate"):
            self.assertEqual(self.tools.count(tool), 1, tool)
        self.assertEqual(self.played, [ACTIONS, ACTIONS])
        self.assertFalse(self.root.exists())
        self.assertEqual(self.worker(resume=True)["kind"], "error")
        self.assertFalse(self.models)
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        self.assertIn("score = 1", (self.root / rev.MAIN).read_text())
        self.assertEqual(len(json.loads((self.root / rev.CHAT).read_text())), 1)
        self.assertFalse((self.root / "resume.json").exists())

    def test_two_steps_resume_hud_then_repair(self):
        result = self.worker(dict(PLAN, implementation_steps=2), edit("0", "10"), DISCONNECT)
        self.assertTrue(result["resumable"])
        self.assertEqual([json.loads(m["user"]).get("phase") for m in self.models], [None, "core", "hud"])
        hud = self.models[-1]
        self.assertIn("score = 10", json.loads(hud["user"])["files"][rev.MAIN])
        self.assertNotIn("genesis_validate_project", self.tools)
        result = self.worker(edit("10", "broken", actions=ACTIONS), DISCONNECT, resume=True)
        self.assertTrue(result["resumable"])
        self.assertEqual(len(self.models), 2)
        self.assertEqual(self.models[0], hud)
        repair = self.models[-1]
        self.assertEqual(repair["stage"], "Gameplay repair")
        self.assertIn("broken gameplay", json.loads(repair["user"])["diagnostic"])
        result = self.worker(edit("broken", "11"), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.models, [repair])
        self.assertEqual(self.played, [ACTIONS, ACTIONS])
        self.assertEqual(self.tools.count("genesis_validate_project"), 2)
        self.assertEqual(self.tools.count("genesis_generate_audio"), 1)
        self.assertFalse(self.root.exists())

    def test_three_steps_resume_with_repaired_asset_specs(self):
        self.request.update(image_provider="external", visual_review=True)
        plan = dict(PLAN, implementation_steps=3, assets=[dict(kind="unknown")])
        fixed = dict(design="Run with `res://art/hero run.jpg`.", assets=[
            dict(kind="sprite", path="res://art/hero run.jpg", frames=8),
            dict(kind="background", path="sky.png")])
        calls = {p: dict(capability="fixture", max_credits=10) for p in ("textures/hero_run.png", "textures/sky.png")}
        with patch("studio_providers.quote", return_value=dict(text="20 credits", fingerprint="cli", calls=calls)):
            estimate = self.worker(plan, fixed)
            self.assertIn("20 credits", estimate["approval"])
            self.assertNotIn("genesis_generate_image", self.tools)
            self.assertEqual([m["stage"] for m in self.models], ["Game design", "Asset repair"])
            result = self.worker(SCENE_EDIT, DISCONNECT, resume=True, approve_assets=True)
        self.assertTrue(result["resumable"], result)
        self.assertEqual([json.loads(m["user"]).get("phase") for m in self.models], ["scene", "core"])
        core = self.models[-1]
        info = json.loads(core["user"])
        self.assertEqual(info["scene_summary"], SCENE_EDIT["summary"])
        self.assertIn("runner", info["files"][rev.SCENE])
        self.assertIn("textures/hero_run.png", info["design"])
        self.assertEqual(info["generated_assets"], ["textures/hero_run.png", "textures/sky.png"])
        self.assertEqual(info["asset_specs"][0], dict(kind="sprite", path="textures/hero_run.png", frames=8,
                         layout="horizontal", width=512, height=64, frame_width=64, frame_height=64))
        self.assertEqual(info["asset_specs"][1]["width"], 640)
        for key in ("SpriteAnimation", "game_ui:spriteFrame(", "0..frames-1", "game_ui:label(text,x,y",
                    "game_ui:button(id,text,x,y"):
            self.assertIn(key, core["system"])
        images = [c.args[1]["provider"] for c in self.server.call_tool.call_args_list
                  if c.args[0] == "genesis_generate_image"]
        self.assertEqual(images, ["external", "external"])
        for change in (dict(image_provider="procedural"), dict(visual_review=False)):
            self.assertIn("different request", self.worker(resume=True, **change)["text"])
            self.assertFalse(self.models)
        self.assertTrue(self.worker(edit("0", "11"), DISCONNECT, resume=True)["resumable"])
        self.assertEqual(self.models[0], core)
        hud = self.models[1]
        info = json.loads(hud["user"])
        self.assertEqual((info["phase"], info["core_summary"]), ("hud", "11"))
        self.assertNotIn("genesis_validate_project", self.tools)
        hud_edit = edit("11", "12", actions=ACTIONS)
        hud_edit["edits"][0]["new"] += ('\ngame_ui:image("textures/sky.png",0,0,640,360)'
                                        '\ngame_ui:spriteFrame("textures/hero_run.png",120,120,64,64,8,0)')
        self.image_widgets = [dict(kind="image", label="textures/sky.png", x=0, y=0, w=640, h=360),
                              dict(kind="image", label="textures/hero_run.png", x=120, y=120, w=64, h=64)]
        review = dict(visual=90, brief_match=90, issues=[], unverified=[])
        result = self.worker(hud_edit, review, resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.models[0], hud)
        self.assertEqual([m["stage"] for m in self.models[1:]], ["Visual review"])
        self.assertEqual(json.loads(result["test"])["visual_review"], review)
        self.assertEqual(self.tools.count("genesis_generate_image"), 2)
        self.assertEqual(self.tools.count("genesis_validate_project"), 1)
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        turn = json.loads((self.root / rev.CHAT).read_text())[-1]
        self.assertEqual(turn["screen_art"], {"textures/hero_run.png": "actor", "textures/sky.png": "background"})
        self.image_widgets = []  # Re-verifying a HUD-only regression must fail without a model request.
        recheck = self.work.parent / "recheck"
        recheck.mkdir()
        failed = self.worker(op="verify", new=False, work=str(recheck))
        self.assertEqual(failed["kind"], "error", failed)
        self.assertIn("No generated", failed["text"])
        self.assertFalse(self.models)

    def test_replan_stages_only_gameplay_preserves_history_and_undo(self):
        init_project(self.root, "3d_physics_arcade")
        self.request.update(new=False, prompt="把原来的弹球重做为 2D 卡牌游戏")
        (self.root / ".studio").mkdir()
        history = [dict(prompt="pinball", summary="old 3D plan", actions=ACTIONS)]
        (self.root / rev.CHAT).write_text(rev.dump(history))
        (self.root / "GAME_DESIGN.md").write_text("old pinball design")
        (self.root / rev.SCENE).write_text('{"entities":[{"name":"pinball"}]}')
        (self.root / "scripts/lib/studio.lua").write_text("return { theme='original' }\n")
        prefix = "storage:setNamespace('studio_original')\n"
        (self.root / rev.MAIN).write_text(prefix + "pinball = require('lib.stars')\n")
        original = rev.snapshot(self.root)
        plan = dict(PLAN, archetype="2d_ui_card", replan=True, implementation_steps=3)
        result = self.worker(plan, SCENE_EDIT, edit("0", "2"), DISCONNECT)
        self.assertTrue(result["resumable"], result)
        self.assertEqual(json.loads(self.models[0]["user"])["allowed"], list(agent.TEMPLATES))
        hud = self.models[-1]
        info = json.loads(hud["user"])
        self.assertEqual((info["current"], info["target_archetype"]), ("3d_physics_arcade", "2d_ui_card"))
        self.assertEqual(info["recent"], [])
        self.assertNotIn("pinball", hud["user"])
        self.assertNotIn("scripts/lib/stars.lua", info["files"])
        self.assertIn("scripts/lib/cards.lua", info["files"])
        self.assertIn("original", info["files"]["scripts/lib/studio.lua"])
        self.assertEqual(rev.snapshot(self.root), original)
        result = self.worker(edit("2", "3"), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.models, [hud])
        self.assertEqual(self.tools.count("genesis_init_project"), 1)
        self.assertTrue(all(map(rev.allowed_change, result["files"])))
        self.assertIn("template remains 3d_physics_arcade", result["summary"])
        self.assertEqual(rev.snapshot(self.root), original)
        self.assertEqual(self.played[0][0], dict(type="click_button", id="start"))
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        self.assertTrue((self.root / rev.MAIN).read_text().startswith(prefix))
        self.assertEqual(rev.check_manifest(self.root)["archetype"], "3d_physics_arcade")
        saved = json.loads((self.root / rev.CHAT).read_text())
        self.assertEqual(saved[:-1], history)
        self.assertEqual(saved[-1]["actions"], self.played[0])
        next_work = self.work.with_name("followup")
        next_work.mkdir()
        self.assertTrue(self.worker(dict(design="Update cards"), DISCONNECT, work=str(next_work))["resumable"])
        followup = json.loads(self.models[-1]["user"])
        self.assertEqual(followup["recent"], saved[-1:])
        self.assertEqual(followup["target_archetype"], "2d_ui_card")
        self.assertNotIn("scripts/lib/stars.lua", followup["files"])
        self.assertEqual(self.worker(op="undo")["kind"], "ready")
        self.assert_restored(original)

    def test_unconfirmed_or_incompatible_replan_suggests_new_game(self):
        init_project(self.root)
        (self.root / "scripts/lib/cards.lua").write_text("return 'my cards'\n")
        original = rev.snapshot(self.root)
        for i, replan in enumerate((False, "true", True)):
            work = self.work / str(i)
            work.mkdir()
            result = self.worker(dict(PLAN, archetype="2d_ui_card", replan=replan), new=False, work=str(work))
            self.assertIn("New game", result["text"])
            self.assertEqual(len(self.models), 1)
            self.assertEqual(rev.snapshot(self.root), original)
            self.assertFalse((work / "review.json").exists())
        self.assertEqual(self.tools.count("genesis_init_project"), 1)

    def test_major_edit_splits_without_replacing_existing_scaffold(self):
        init_project(self.root)
        plan = dict(PLAN, implementation_steps=3, major_edit=True, assets=[dict(kind="sprite", path="star")])
        result = self.worker(plan, SCENE_EDIT, edit("0", "1"), edit("1", "2"), new=False)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual([json.loads(m["user"]).get("phase") for m in self.models], [None, "scene", "core", "hud"])
        self.assertNotIn("genesis_init_project", self.tools)
        images = [c.args[1]["provider"] for c in self.server.call_tool.call_args_list
                  if c.args[0] == "genesis_generate_image"]
        self.assertEqual(images, ["procedural"])

    @patch.dict(agent.os.environ, GENESIS_IMAGE_PROVIDER="", GENESIS_IMAGE_API_URL="", GENESIS_IMAGE_API_KEY="",
                PYTHONDONTWRITEBYTECODE="1")
    @patch.object(agent, "report")
    def test_real_cli_platformer_seed_is_reviewable(self, report):
        from genesis_mcp_server import GenesisMcpServer

        server = GenesisMcpServer()
        self.addCleanup(server.shutdown)
        agent.scaffold(server, self.root, "Pinball", "3d_physics_arcade")
        project = self.work / "project"
        base = rev.checkout(self.root, project)
        _, paths, specs = agent.stage_replan(server, project, "Runner", "2d_platformer")
        self.assertEqual(rev.snapshot(self.root), base)
        review = rev.review(self.root, self.work, base, False, "Review")
        self.assertIn(rev.MAIN, review["files"])
        self.assertIn(rev.SCENE, review["files"])
        self.assertNotIn(rev.MANIFEST, review["files"])
        self.assertNotIn("scripts/lib/studio.lua", review["files"])
        self.assertIn("textures/hero_sheet.png", paths)
        sheets = {s["path"]: s for s in specs}
        self.assertEqual(sheets["textures/hero_sheet.png"]["frames"], 4)
        self.assertEqual(sheets["textures/coin_sheet.png"]["frame_width"], 32)
        rev.apply(self.root, self.work)
        rev.undo(self.root)
        self.assert_restored(base)

    def test_three_steps_share_one_read_and_two_repairs(self):
        invalid = dict(PLAN, implementation_steps=3, assets=[dict(kind="unknown")])
        result = self.worker(invalid, invalid, PLAN, dict(read=["scripts/lib/stars.lua"]), SCENE_EDIT,
                             edit("0", "0"), edit("0", "1"), edit("1", "1"), edit("1", "2"))
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(self.models), 9)
        self.assertEqual([json.loads(m["user"]).get("phase") for m in self.models[3:]],
                         ["scene", "scene", "core", "core", "hud", "hud"])
        self.assertEqual([m["stage"] for m in self.models].count("Gameplay repair"), 2)

    def test_invalid_click_repairs_inputs_not_game_code(self):
        invalid = [*ACTIONS, dict(type="click", x=640, y=360)]
        result = self.worker(PLAN, edit("0", "17", actions=invalid), DISCONNECT)
        self.assertTrue(result["resumable"], result)
        self.assertIn("640x360", self.models[1]["system"])
        repair = self.models[-1]
        self.assertEqual(repair["stage"], "Playtest input repair")
        self.assertIn("0..639", repair["system"])
        self.assertIn("0..359", repair["system"])
        info = json.loads(repair["user"])
        self.assertIn("input 2: click.x", info["diagnostic"])
        self.assertEqual(json.loads(info["previous_actions"]), invalid)
        self.assertNotIn("api", info)
        self.assertNotIn("files", info)
        self.assertNotIn("genesis_playtest_open", self.tools)

        fixed = [*ACTIONS, dict(type="click", x=320, y=180)]
        result = self.worker(dict(actions=fixed), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.models, [repair])
        self.assertEqual(self.played, [fixed, fixed])
        self.assertEqual(self.tools.count("genesis_init_project"), 1)
        self.assertEqual(self.tools.count("genesis_bench_evaluate"), 1)
        self.assertFalse(self.root.exists())
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        self.assertIn("score = 17", (self.root / rev.MAIN).read_text())
        self.assertEqual(json.loads((self.root / rev.CHAT).read_text())[-1]["actions"], fixed)

    def test_input_repair_is_bounded_and_cannot_replace_files(self):
        invalid = [dict(type="click", x=320, y=360)]
        result = self.worker(PLAN, edit("0", "17", actions=invalid),
                             edit("17", "99", actions=ACTIONS), dict(actions=invalid))
        self.assertTrue(result["resumable"], result)
        self.assertIn("click.y", result["text"])
        self.assertEqual([m["stage"] for m in self.models[2:]], ["Playtest input repair"] * 2)
        self.assertIn("score = 17", (self.work / "project" / rev.MAIN).read_text())
        self.assertFalse(self.played)
        self.assertTrue(self.worker(dict(actions=[]), resume=True)["resumable"])
        self.assertEqual(len(self.models), 1)
        result = self.worker(dict(actions=ACTIONS), resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(self.models), 1)
        self.assertEqual(self.played, [ACTIONS, ACTIONS])

    def test_integral_clicks_are_normalized_before_play_and_save(self):
        actions = [dict(type="click", x=320.0, y="180"), dict(type="click", x="639.0", y=359)]
        result = self.worker(PLAN, edit("0", "17", actions=actions))
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(len(self.models), 2)
        self.assertEqual(self.worker(op="apply")["kind"], "ready")
        saved = json.loads((self.root / rev.CHAT).read_text())[-1]["actions"]
        for sequence in [*self.played, saved]:
            self.assertEqual(sequence, [dict(type="click", x=320, y=180), dict(type="click", x=639, y=359)])
            for click in sequence:
                self.assertIs(type(click["x"]), int)
                self.assertIs(type(click["y"]), int)

    def test_shared_read_and_repair_budget_survives_disconnect(self):
        invalid = dict(PLAN, implementation_steps=2, assets=[dict(kind="unknown")])
        read = dict(read=["scripts/lib/stars.lua"])
        result = self.worker(invalid, invalid, PLAN, read, edit("0", "1"), edit("1", "broken"),
                             edit("broken", "broken_again"), DISCONNECT)
        self.assertTrue(result["resumable"], result)
        self.assertEqual(len(self.models), 8)
        last = self.models[-1]
        result = self.worker(read, resume=True)
        self.assertEqual(self.models, [last])
        self.assertIn("Only one read", result["text"])
        self.assertFalse(result["resumable"])
        self.assertFalse((self.work / "review.json").exists())
        self.assertEqual(self.worker(resume=True)["kind"], "error")
        self.assertFalse(self.models)

    def test_conflicts_before_resume_and_after_review(self):
        init_project(self.root)
        self.request["new"] = False
        result = self.worker(dict(PLAN, implementation_steps=2), DISCONNECT)
        self.assertTrue(result["resumable"])
        failed = self.models[-1]
        self.assertEqual(json.loads(failed["user"])["phase"], "single")
        other = self.work.with_name("other")
        shutil.copytree(self.work, other)
        for key, value in (("root", str(other / "project")), ("new", True), ("prompt", "other"),
                           ("template", "2d_ui_card"), ("backend", "gl"), ("benchmark", False),
                           ("work", str(other)), ("op", "verify")):
            with self.subTest(key=key):
                self.assertEqual(self.worker(resume=True, **{key: value})["kind"], "error")
                self.assertFalse(self.models)
        main = self.root / rev.MAIN
        main.write_text("external edit\n")
        self.assertIn("Project changed", self.worker(resume=True)["text"])
        self.assertFalse(self.models)
        self.assertEqual(main.read_text(), "external edit\n")
        main.write_text("score = 0\n")
        original = rev.snapshot(self.root)
        self.assertEqual(self.worker(edit("0", "42"), resume=True)["kind"], "ready")
        self.assertEqual(self.models, [failed])
        self.assertEqual(rev.snapshot(self.root), original)
        main.write_text("new edit\n")
        self.assertIn("Project changed", self.worker(op="apply")["text"])
        self.assertEqual(main.read_text(), "new edit\n")
        self.assertFalse((self.root / rev.CHAT).exists())

    def test_changed_draft_or_occupied_destination_stops_before_model(self):
        self.assertTrue(self.worker(PLAN, DISCONNECT)["resumable"])
        self.root.mkdir()
        self.assertEqual(self.worker(resume=True)["kind"], "error")
        self.assertFalse(self.models)
        self.root.rmdir()
        (self.work / "project/audio/star.wav").write_bytes(b"changed")
        self.assertIn("Draft changed", self.worker(resume=True)["text"])
        self.assertFalse(self.models)

    def test_link_to_source_is_not_a_private_copy_even_with_matching_hash(self):
        init_project(self.root)
        self.request["new"] = False
        self.assertTrue(self.worker(PLAN, DISCONNECT)["resumable"])
        main = self.work / "project" / rev.MAIN
        main.unlink()
        main.hardlink_to(self.root / rev.MAIN)
        self.assertIn("Draft changed", self.worker(edit("0", "42"), resume=True)["text"])
        self.assertFalse(self.models)
        self.assertEqual((self.root / rev.MAIN).read_text(), "score = 0\n")

    def test_only_retryable_implementation_errors_offer_resume(self):
        for i, answers in enumerate(((DISCONNECT,), (dict(PLAN, assets=[{}]), DISCONNECT),
                                     (PLAN, dict(error="cancelled")), (PLAN,))):
            work = self.work / str(i)
            work.mkdir()
            with self.subTest(case=i):
                result = self.worker(*answers, work=str(work))
                self.assertEqual(result["kind"], "error")
                self.assertFalse(result["resumable"])
                self.assertEqual(len(self.models), 1 if i == 0 else 2)
                self.assertFalse((work / "resume.json").exists())
                self.assertFalse(self.root.exists())


if __name__ == "__main__":
    unittest.main()
