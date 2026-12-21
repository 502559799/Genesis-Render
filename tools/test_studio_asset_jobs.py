"""Exercise the Editor/worker consent boundary without contacting any service."""

import base64
import io
import json
import os
from pathlib import Path
import shutil
import sys
import unittest
from unittest.mock import patch

from PIL import Image, ImageDraw

import studio_agent as agent
import studio_revision as rev
from studio_checks import AssetPlanError, validate_assets
from studio_providers import quote
import test_studio_resume as fixture


MODELS = Path(__file__).resolve().parents[1] / "assets/models"
HERO = dict(kind="model", path="models/courier.glb", prompt="Original courier in a relaxed A pose", rig=True)
CONCEPT = dict(kind="concept", path="textures/guide.png", prompt="Full body courier with a yellow jacket")
PLAN = dict(archetype="3d_physics_arcade", design="Jump through the clouds", assets=[
    dict(HERO, image="art/guide.jpg", path="actors/courier.fbx"),
    dict(CONCEPT, path="art/guide.jpg"),
    dict(kind="sfx", path="audio/jump.wav", preset="jump"),
])
MESH = dict(model=HERO["path"], auto_normalize_size=1.8)
ATTACH = dict(summary="Use the animated courier", edits=[dict(
    path=rev.SCENE, content=json.dumps(dict(entities=[dict(name="Courier", mesh=MESH)])))])


def estimate(items, version="v1"):
    calls = {i["path"]: dict(capability="mesh" if i["kind"] == "model" else "art", max_credits=10)
             for i in items}
    return dict(text=f"Offline quote {version}", calls=calls, fingerprint=version)


class AssetWorkflowTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.f.request.update(image_provider="external", external_3d=True, auto_rig=True, template=PLAN["archetype"])
        self.project = self.f.work / "project"
        self.generated = []
        self.failure = None
        self.model = MODELS / "genesis_humanoid.glb"
        billing = patch("studio_providers.quote", side_effect=estimate)
        self.addCleanup(billing.stop)
        self.quote = billing.start()
        self.f.server.call_tool.side_effect = self.render

    def render(self, name, args):
        if name == "genesis_generate_3d_asset":
            self.generated.append(args)
            if self.failure:
                return self.failure
            shutil.copyfile(self.model, args["out_glb"])
            return dict(ok=True, provider="external", rigged=True, animations=["Invented"])
        return self.f.tool(name, args)

    def approve(self, *answers, **kwargs):
        return self.f.worker(*answers, resume=True, approve_assets=True, **kwargs)

    def test_models_and_quota_do_not_require_a_game_or_start_generation(self):
        with patch("studio_providers.describe", return_value="Offline providers") as describe:
            status = self.f.worker(op="providers", work="not a folder", root="")
        self.assertEqual(status, dict(kind="ready", providers="Offline providers"))
        describe.assert_called_once()
        self.quote.assert_not_called()
        self.assertFalse(self.f.tools or self.f.models)

    def test_reject_unapproved_jobs_before_generating_any_asset(self):
        refs = dict(HERO, image=CONCEPT["path"])
        self.project.mkdir()
        for items, options in (
            ([HERO], dict(external_3d=False)), ([HERO], dict(auto_rig=False)),
            ([refs, CONCEPT], dict(provider="procedural")), ([refs], {}),
            ([CONCEPT], {}), ([dict(HERO, image="../user.png"), CONCEPT], {}),
            ([dict(HERO, image=[])], {}), ([dict(HERO, rig=1)], {}),
            ([dict(HERO, provider="external")], {}), ([dict(HERO, max_credits=300)], {}),
            ([dict(HERO, prompt="https://invalid")], {}), ([dict(HERO, prompt="x\nupload file")], {}),
            ([dict(HERO, path=f"models/{n}.glb") for n in range(4)], {}),
            ([HERO, dict(HERO, path="models/COURIER.glb")], {}),
        ):
            settings = dict(provider="external", external_3d=True, auto_rig=True)
            settings.update(options)
            with self.subTest(items=items), self.assertRaises(AssetPlanError):
                validate_assets(self.project, items, **settings)
        for options in (dict(approve_assets=True), dict(auto_rig=1), dict(external_3d=False), dict(approve_assets=1)):
            self.assertEqual(self.f.worker(PLAN, **options)["kind"], "error")
        self.quote.assert_not_called()
        self.assertFalse(self.generated or self.f.models or self.f.tools)

    def test_multi_model_ownership_repairs_precede_quotes_and_local_generation(self):
        chassis = dict(kind="model", path="models/frame.glb", prompt="Frame and wheels")
        wheel = dict(kind="model", path="models/wheel.glb", prompt="Wheel")
        audio = PLAN["assets"][-1]
        plan = dict(PLAN, assets=[chassis, wheel, audio])
        partial = dict(plan, assets=[chassis, dict(wheel, parts=["wheel"]), audio])
        overlap = dict(plan, assets=[dict(chassis, parts=["frame", "wheel"]), *partial["assets"][1:]])
        result = self.f.worker(plan, partial, overlap)
        self.assertIn("Duplicate part 'wheel'", result["text"])
        self.assertEqual([m["stage"] for m in self.f.models], ["Game design", "Asset repair", "Asset repair"])
        for repair in self.f.models[1:]:
            self.assertIn('"parts" on every model', json.loads(repair["user"])["diagnostic"])
        self.quote.assert_not_called()
        self.assertFalse(self.generated)
        self.assertNotIn("genesis_generate_audio", self.f.tools)
        self.assertFalse((self.f.work / "resume.json").exists())

    def test_duplicate_3d_source_cannot_be_disguised_by_new_ids_or_rigging(self):
        actor = dict(HERO, parts=["actor"])
        copy = dict(HERO, path="models/other.glb", parts=["other"], rig=False)
        other = dict(CONCEPT, path="textures/other.png", prompt="  " + CONCEPT["prompt"].upper())
        self.project.mkdir()
        with self.assertRaisesRegex(AssetPlanError, "Duplicate model"):
            validate_assets(self.project, [actor, copy], external_3d=True, auto_rig=True)
        for concepts in ([CONCEPT], [CONCEPT, other]):
            items = [*concepts, dict(actor, image=CONCEPT["path"]),
                     dict(copy, prompt="Different caption", image=concepts[-1]["path"])]
            with self.subTest(concepts=concepts), self.assertRaisesRegex(AssetPlanError, "Duplicate model"):
                validate_assets(self.project, items, provider="external", external_3d=True, auto_rig=True)

    def test_stale_queue_cannot_requote_or_resubmit_a_completed_model(self):
        self.assertIn("approval", self.f.worker(dict(PLAN, assets=[dict(HERO, rig=False)])))
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        checkpoint = self.f.work / "resume.json"
        record = json.loads(checkpoint.read_text())
        record["draft"]["pending_assets"] = [dict(HERO, rig=False)]
        checkpoint.write_text(rev.dump(record))
        self.quote.reset_mock()
        result = self.f.worker(resume=True)
        self.assertIn("already staged", result["text"])
        self.assertTrue(result["resumable"])
        self.quote.assert_not_called()
        self.assertEqual(len(self.generated), 1)

    def test_pre_parts_approved_batch_resumes_only_unfinished_models(self):
        self.model = MODELS / "webgpu_validation.glb"
        models = [dict(kind="model", path=f"models/{name}.glb", prompt=name)
                  for name in ("frame", "wheel", "seat")]
        plan = dict(PLAN, assets=[dict(m, parts=[m["prompt"]]) for m in models])
        self.assertIn("approval", self.f.worker(plan))
        with patch("studio_provider_run.time_limit", side_effect=[1, 3600]):
            self.assertIn("Paused before models/wheel.glb", self.approve()["text"])
        checkpoint = self.f.work / "resume.json"
        record = json.loads(checkpoint.read_text())
        draft = record["draft"]
        self.assertEqual(draft["completed_assets"], [models[0]["path"]])
        for item in draft["pending_assets"] + draft["task"]["asset_specs"]:
            item.pop("parts", None)  # Emulate a partial batch approved by the earlier worker.
        checkpoint.write_text(rev.dump(record))

        self.assertIn("Already verified", self.f.worker(resume=True)["approval"])
        self.assertEqual(self.quote.call_args.args[0], models[1:])
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        self.assertEqual([call["prompt"] for call in self.generated], ["frame", "wheel", "seat"])
        self.assertEqual([m["stage"] for m in self.f.models], ["Gameplay generation"])

    def test_reprice_before_upload_and_resume_without_double_billing(self):
        result = self.f.worker(PLAN)
        self.assertIn("approval", result, result)
        for expected in ("Offline quote v1", CONCEPT["path"], CONCEPT["prompt"], HERO["path"], "Upload", "rigging"):
            self.assertIn(expected, result["approval"])
        self.assertNotIn("files", result)
        self.assertEqual(len(self.f.models), 1)
        self.assertEqual(self.f.tools.count("genesis_generate_audio"), 1)
        self.assertNotIn("genesis_generate_image", self.f.tools)
        self.assertIn("different request", self.approve(auto_rig=False)["text"])
        self.quote.side_effect = lambda items: estimate(items, "v2")
        changed = self.approve()
        self.assertIn("Offline quote v2", changed["approval"])
        self.assertIn("changed", changed["approval"])
        self.assertFalse(self.generated)
        self.assertNotIn("genesis_generate_image", self.f.tools)

        self.failure = dict(ok=False, error_code="timeout", error="private diagnostic")
        result = self.approve()
        self.assertTrue(result["asset_retry"] and result["resumable"], result)
        self.assertIn(HERO["path"], result["text"])
        self.assertNotIn("private diagnostic", str(result))
        self.assertFalse(self.f.models or self.f.root.exists())
        self.assertEqual(len(self.generated), 1)
        self.assertTrue((self.project / CONCEPT["path"]).is_file())
        self.assertFalse((self.project / HERO["path"]).exists())
        self.assertEqual(self.approve()["kind"], "error")
        retry = self.f.worker(resume=True)
        self.assertIn("Already verified", retry["approval"])
        self.assertNotIn(CONCEPT["prompt"], retry["approval"])
        self.assertEqual(len(self.generated), 1)
        self.assertEqual([i["path"] for i in self.quote.call_args.args[0]], [HERO["path"]])
        self.failure = None
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        self.assertEqual(len(self.generated), 2)
        for call in self.generated:
            self.assertEqual(Path(call["image_path"]), (self.project / CONCEPT["path"]).resolve())
            self.assertEqual((call["capability"], call["max_credits"], call["auto_rig"]), ("mesh", 10, True))
        task = json.loads(self.f.models[0]["user"])
        specs = {s["path"]: s for s in task["asset_specs"]}
        self.assertEqual(specs[CONCEPT["path"]]["width"], 768)
        self.assertTrue(specs[HERO["path"]]["rigged"])
        self.assertIn("Walk", specs[HERO["path"]]["animations"])
        self.assertNotIn("Invented", str(task))
        self.assertNotIn("Offline quote", str(task))
        self.assertIn("AnimationPlayer", self.f.models[0]["system"])
        self.quote.reset_mock()
        self.assertIn("no pending asset quote", self.approve()["text"])
        # A valid code edit that never mounts the model must trigger a code-only repair.
        result = self.f.worker(fixture.edit("0", "1", actions=fixture.ACTIONS), ATTACH, resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertIn(HERO["path"], json.loads(self.f.models[1]["user"])["diagnostic"])
        self.assertIn(HERO["path"], result["files"])
        self.assertEqual(self.f.played, [fixture.ACTIONS, fixture.ACTIONS])
        self.quote.assert_not_called()
        self.assertEqual(self.f.tools.count("genesis_generate_image"), 1)
        self.assertEqual(len(self.generated), 2)
        self.assertEqual(self.f.worker(op="apply")["kind"], "ready")
        self.assertEqual(rev.digest(self.f.root / HERO["path"]), rev.digest(self.model))
        self.assertFalse((self.f.root / "resume.json").exists())

    def test_quote_failure_and_concept_tampering_stop_before_upload(self):
        self.quote.side_effect = ValueError("Insufficient credits")
        result = self.f.worker(PLAN)
        self.assertTrue(result["asset_retry"], result)
        self.assertNotIn("genesis_generate_image", self.f.tools)
        self.quote.side_effect = estimate
        self.assertIn("approval", self.f.worker(resume=True))
        self.failure = dict(ok=False, error_code="quota")
        self.assertTrue(self.approve()["asset_retry"])
        (self.project / CONCEPT["path"]).write_bytes(b"changed after validation")
        self.assertIn("Draft changed", self.f.worker(resume=True)["text"])
        self.assertEqual(len(self.generated), 1)

    def test_paid_art_survives_exhausted_gameplay_repairs(self):
        plan = dict(fixture.PLAN, assets=[dict(kind="sprite", path="textures/robot.png", frames=3)])
        self.assertIn("3 frame(s)", self.f.worker(plan)["approval"])
        missing = fixture.edit("0", "broken")
        missing["edits"].append(dict(path="scripts/lib/unused.lua", content="return 'textures/robot.png'"))
        result = self.approve(missing, fixture.edit("broken", "broken2"),
                              fixture.edit("broken2", "broken3"))
        self.assertIn("textures/robot.png", json.loads(self.f.models[1]["user"])["diagnostic"])
        self.assertTrue(result["resumable"], result)
        self.assertIn("verified assets kept", result["text"])
        self.assertNotIn("asset_retry", result)
        self.quote.reset_mock()
        unused = fixture.edit("broken3", "16")
        unused["edits"][0]["new"] += '\nlocal unused = "textures/robot.png"'
        result = self.f.worker(unused, resume=True)
        self.assertTrue(result["resumable"], result)
        self.assertIn("No generated sprite reached", result["text"])
        self.assertFalse((self.f.work / "review.json").exists())
        fixed = fixture.edit("16", "17")
        fixed["edits"][0]["new"] += '\ngame_ui:spriteFrame("textures/robot.png",10,10,64,64,3,0)'
        self.f.image_widgets = [dict(kind="image", label="textures/robot.png", x=10, y=10, w=64, h=64)]
        result = self.f.worker(fixed, resume=True)
        self.assertEqual(result["kind"], "ready", result)
        self.assertEqual(self.f.tools.count("genesis_generate_image"), 1)
        self.quote.assert_not_called()

    def test_failed_rig_is_not_accepted_as_a_static_model(self):
        self.model = MODELS / "webgpu_validation.glb"
        self.f.request.update(image_provider="procedural")
        plan = dict(PLAN, assets=[HERO])
        self.assertIn("approval", self.f.worker(plan))
        result = self.approve()
        self.assertTrue(result["asset_retry"], result)
        self.assertIn("skin", result["text"].lower())
        self.assertFalse((self.project / HERO["path"]).exists())
        self.assertNotIn("image_path", self.generated[0])
        self.assertNotIn("genesis_generate_image", self.f.tools)

    def test_existing_game_reuses_previous_models_without_quoting(self):
        fixture.init_project(self.f.root, PLAN["archetype"])
        (self.f.root / "models").mkdir()
        shutil.copyfile(self.model, self.f.root / HERO["path"])
        result = self.f.worker(dict(PLAN, assets=[]), ATTACH, new=False)
        self.assertEqual(result["kind"], "ready", result)
        for call in self.f.models:
            self.assertEqual(json.loads(call["user"])["existing_models"], [HERO["path"]])
        self.assertNotIn(HERO["path"], result["files"])
        self.assertFalse(self.generated)
        self.quote.assert_not_called()

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "requires the real Player")
    @patch.object(agent, "report")
    def test_concept_through_asset_hub_to_real_player_and_standalone_package(self, report):
        from genesis_mcp_server import GenesisMcpServer, asset_hub
        from genesis_pack import read_package

        self.quote.side_effect = quote

        # Match the two CLI output formats, including separate model/rig costs.
        probe = ["-B", "-I", "-c", """
import sys
print({"quota": '{"ok":true,"available":100}',
       "capabilities": '''gpt-image-2.image_gen v1.0 5 credits
tripo3d.model_gen v2.1 30 credits
tripo3d.rigging v1.1 10 credits'''}[sys.argv[1]])
"""]

        def provider(cmd, args, timeout):
            output = Path(args[args.index("--out") + 1])
            if args[0] == "gen-image":
                self.assertEqual(args[args.index("--max-credits") + 1], "5")
                image = Image.new("RGB", (768, 768), "white")
                ImageDraw.Draw(image).ellipse((200, 70, 568, 690), "blue")
                image.save(output)
            elif args[0] == "gen-3d":
                self.assertEqual(args[args.index("--max-credits") + 1], "30")
                self.assertIn("--rig", args)
                self.assertEqual(Path(args[args.index("--image") + 1]), self.project / CONCEPT["path"])
                shutil.copyfile(self.model, output)
            else:
                self.fail(args[0])
            return dict(ok=True, rigged=True)

        reviews = []

        def answer(system, task, *, stage, image_png=None):
            if stage == "Game design":
                model, *rest = PLAN["assets"]
                return dict(PLAN, brief=fixture.BRIEF, assets=[dict(model, anchor="HeroPivot"), *rest])
            if stage == "Assembly review":
                self.assertEqual(set(task["subjects"]), {"scene", "A1"})
                hero = task["subjects"]["A1"]
                self.assertEqual((hero["tile"], hero["kind"]), ("A1", "model"))
                self.assertEqual(len(hero["bounds"]), 2)
                with Image.open(io.BytesIO(base64.b64decode(image_png, validate=True))) as sheet:
                    self.assertEqual(sheet.size, (820, 720))
                    self.assertEqual(sheet.getpixel((730, 98)), (0, 0, 255))
                issue = "duplicate" if not reviews else "ok"
                reviews.append(issue)
                return dict(visual=90, brief_match=87, unverified=[], subjects={
                    "scene": dict(first="ok", second="ok", evidence="Clear HUD"),
                    "A1": dict(first=issue, second=issue, evidence="Extra courier" if issue != "ok" else "One courier")})
            if "diagnostic" in task:
                if reviews:
                    self.assertIn("Extra courier", task["diagnostic"])
                    scene = json.loads(task["files"][rev.SCENE])
                    scene["entities"] = [e for e in scene["entities"] if e["name"] != "Bystander"]
                    return dict(summary="Remove duplicate courier", edits=[dict(path=rev.SCENE, content=json.dumps(scene))])
                self.assertIn("GLB outside main view", task["diagnostic"])
                return dict(summary="Keep the courier in view", edits=[
                    dict(path=rev.MAIN, old="vec3(9999,", new="vec3(state.x,")])
            scene = json.loads(task["files"][rev.SCENE])
            hero = next(e for e in scene["entities"] if e["name"] == "Hero")
            hero["mesh"] = MESH
            hero["parent"] = "HeroPivot"
            hero["transform"]["position"] = [0, 0, 0]
            scene["entities"].insert(0, dict(name="HeroPivot", transform=dict(position=[0, 0, 0])))
            # The decorative copy remains in view. It must not satisfy the pivot check.
            scene["entities"].append(dict(name="Bystander", mesh=MESH, transform=dict(position=[2, 0, 0])))
            return dict(summary="Jump with the courier", edits=[
                dict(path=rev.SCENE, content=json.dumps(scene)),
                dict(path=rev.MAIN, old="state.score + studio.points",
                     new='state.score + 17; audio:playFile("audio/jump.wav", -8)'),
                # Static placement is valid, but Lua moves the rig out of view.
                dict(path=rev.MAIN, old="vec3(state.x,", new="vec3(9999,")])

        server = GenesisMcpServer()
        self.addCleanup(server.shutdown)
        request = dict(self.f.request, backend=os.environ["GENESIS_STUDIO_GPU"], benchmark=False,
                       visual_review=True, assembly_review=True)

        def run(**params):
            return agent.prepare(dict(request, **params), self.f.root, self.f.work, server)

        with patch.object(agent, "ask", side_effect=answer), \
                patch.object(asset_hub, "_load_external_provider_cfg", return_value=dict(cmd=[sys.executable, *probe])), \
                patch.object(asset_hub, "_run_external_provider", side_effect=provider) as cli:
            self.assertIn("design_review", run(review_design=True))
            self.assertIn("Total quote: 45 credits; spending cap: 65 credits", run(resume=True, accept_design=True)["approval"])
            cli.assert_not_called()
            result = run(resume=True, approve_assets=True)
        self.assertEqual([call.args[1][0] for call in cli.call_args_list], ["gen-image", "gen-3d"])
        self.assertEqual(reviews, ["duplicate", "ok"])
        self.assertIn("Extra courier", result["quality"])
        self.assertNotIn("Bystander", (self.project / rev.SCENE).read_text())
        check = json.loads(result["test"])
        self.assertEqual(check["after"]["score"], 17)
        self.assertIn("main-view bounds (2/2)", result["assembly"])
        self.assertIn("reference only for models/courier.glb", result["assembly"])
        self.assertEqual(len(check["assembly"]), 3)
        self.assertTrue(all(item["package_match"] for item in check["assembly"]))
        self.assertTrue(any("GLB outside main view" in str(call) for call in report.call_args_list))
        self.assertLessEqual(check["visual_checks"]["package_frame_delta"], 2)
        self.assertIn(HERO["path"], [name for name, *_ in read_package(self.project / rev.PACKAGE)[1]])
        self.assertFalse(self.f.root.exists() or server.sessions)
        rev.apply(self.f.root, self.f.work)
        verify_work = self.f.work / "offline"
        verify_work.mkdir()
        with patch.object(agent, "ask", side_effect=AssertionError("offline verify requested a model")):
            verified = agent.prepare(dict(request, op="verify", new=False), self.f.root, verify_work, server)
        self.assertEqual(result["assembly"], verified["assembly"])
