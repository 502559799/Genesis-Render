"""Offline recovery through the worker, Asset Hub and an isolated CLI subprocess."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import unittest
from unittest.mock import patch

from PIL import Image

from genesis_mcp_server import GenesisMcpServer, asset_hub
import studio_agent as agent
import studio_provider_run as runner
import studio_revision as rev
from test_studio_asset_jobs import CONCEPT, HERO, MODELS, estimate
import test_studio_resume as fixture


BACKGROUND = dict(kind="background", path="textures/stage.png", prompt="Dark wooden stage with teal inlays")
PLAN = dict(fixture.PLAN, assets=[*fixture.PLAN["assets"], BACKGROUND])

# Match the installed adapter's decoded responses, not its authentication or transport.
ADAPTER = r'''
import io, json, urllib.request
from pathlib import Path
here = Path(__file__).parent

def trace(action):
    with (here / "calls").open("a") as log:
        print(action, file=log)

def _unwrap(response):
    return response

def _submit_and_poll(project_id, capability_kind):
    rig = capability_kind.endswith(".rigging")
    _unwrap({"Task": {"TaskID": "rig-22" if rig else "task-11"}, "ResourceID": "23"})
    _unwrap({"Task": {"Progress": "47"}})
    if capability_kind == "art" and (here / "status").exists():
        # The installed CLI always tries to read a numeric model detail after polling.
        poll = {"project_id": project_id, "request_json": json.dumps({"TaskID": "task-11"})}
        task = _unwrap(_http_json("/api/v1/cli/tasks/get", poll))["Task"]
        assert task["Status"] == 4
        return _http_json("/api/v1/cli/assets/detail", {"asset_id": 23}, token=get_access_token(), timeout=45)
    if capability_kind != "model.before.rig":
        raise RuntimeError("provider timed out private-diagnostic")

def main(args):
    trace(args[0])
    if "--rig" in args:
        _submit_and_poll(9, "model.before.rig")
        _submit_and_poll(9, "tripo3d.rigging")
    detail = _submit_and_poll(9, "art" if args[0] == "gen-image" else "model")
    url = detail["asset"]["artifacts"][0]["url"]
    with urllib.request.urlopen(url, timeout=90) as response:
        Path(args[args.index("--out") + 1]).write_bytes(response.read())
    print(json.dumps({"ok": True}))
    return 0

def get_access_token():
    return "fake"

def _http_json(path, body, **kwargs):
    status = (here / "status").read_text()
    if path == "/api/v1/cli/tasks/get":
        task_id = json.loads(body["request_json"])["TaskID"]
        assert body["project_id"] == 9
        trace("check " + task_id)
        if status == "unknown":
            raise RuntimeError("private-diagnostic")
        if status == "mismatch":
            return {"Task": {"TaskID": "unrelated", "Status": 4}}
        if status.startswith("image"):
            output = {"AssetID": "image:23:2", "Format": "png"}
            task = dict(TaskID=task_id, Status=4, Progress=100, BillingResourceID=23,
                        BillingResourceType="image", Outputs=[output])
            if status == "image-other-task":
                task["TaskID"] = "unrelated"
            if status == "image-other-billing":
                task["BillingResourceID"] = 24
            if status == "image-other-output":
                output["AssetID"] = "image:24:2"
            if status == "image-absent":
                task["Outputs"] = []
            if status == "image-wrong-format":
                output["Format"] = "jpeg"
            return {"Task": task}
        return {"Task": {"TaskID": task_id, "Status": int(status), "Progress": 78}}
    if path == "/api/v1/cli/assets/download":
        assert body == {"asset_id": "image:23:2", "format": "png"} and kwargs["token"] == "fake"
        trace("sign")
        if status == "image-no-link":
            raise RuntimeError("private-diagnostic")
        if status == "image-insecure":
            return {"url": "http://fixture.invalid/private-diagnostic"}
        return {"url": "https://fixture.invalid/artifact"}
    assert path == "/api/v1/cli/assets/detail" and body == {"asset_id": 23}
    trace("detail")
    if status.startswith("image"):
        raise RuntimeError("code 10004 asset not found")
    return {"asset": {"artifacts": [{"status": "success", "url": "https://fixture.invalid/artifact"}]}}

def download(url, timeout):
    assert url == "https://fixture.invalid/artifact"
    trace("download")
    if (here / "status").read_text() == "image-disconnect":
        raise OSError("private-diagnostic")
    return io.BytesIO((here / "output").read_bytes())

urllib.request.urlopen = download

def inject_humanoid_animations(source, target):
    trace("local clips")
'''


class RecoveryTest(unittest.TestCase):
    def setUp(self):
        self.f = fixture.StudioResumeTest()
        self.f.setUp()
        self.addCleanup(self.f.doCleanups)
        self.f.request.update(image_provider="external", local_background=False)
        self.project = self.f.work / "project"
        self.checkpoint = self.f.work / "resume.json"
        self.folder = self.f.work.parent
        script = self.folder / "aistudio_provider.py"
        script.write_text(ADAPTER)
        self.status = self.folder / "status"
        self.artifact = self.folder / "output"
        self.cfg = dict(cmd=[sys.executable, str(script)])
        self.start(patch.object(asset_hub, "_load_external_provider_cfg", return_value=self.cfg))
        self.quote = self.start(patch("studio_providers.quote", side_effect=estimate))
        self.progress = self.start(patch.object(agent, "report"))
        self.server = GenesisMcpServer()
        self.addCleanup(self.server.shutdown)
        self.f.server.call_tool.side_effect = self.render

    def start(self, patcher):
        self.addCleanup(patcher.stop)
        return patcher.start()

    def render(self, name, args):
        if name in ("genesis_generate_image", "genesis_generate_3d_asset"):
            return self.server.call_tool(name, args)
        return self.f.tool(name, args)

    def calls(self):
        return (self.folder / "calls").read_text().splitlines()

    def saved(self):
        return json.loads(self.checkpoint.read_text())["draft"]

    def approve(self, *answers, **kwargs):
        return self.f.worker(*answers, resume=True, approve_assets=True, **kwargs)

    def interrupt(self, plan=PLAN, task="task-11"):
        self.assertIn("approval", self.f.worker(plan))
        self.assertFalse((self.folder / "calls").exists())
        result = self.approve()
        self.assertTrue(result.get("check_original"), result)
        self.assertIn("Provider timed out", result["text"])
        self.assertIn(task, result["text"])
        self.assertIn(f"task {task} / 47% / elapsed", str(self.progress.call_args_list))
        record = self.saved()
        self.assertEqual(record["remote_job"]["task_id"], task)
        self.assertNotIn("private-diagnostic", str((record, result, self.progress.call_args_list)))
        self.assertNotIn(str(self.folder), str(record["remote_job"]))
        self.assertFalse(record["asset_approval"])
        self.quote.reset_mock()
        return result

    def background(self):
        image = Image.new("RGB", (1280, 720), "navy")
        image.paste("cyan", (30, 50, 120, 700))
        image.save(self.artifact, format="PNG")

    def test_typed_image_first_submission_and_standalone_hub(self):
        self.background()
        self.status.write_text("image")
        self.assertIn("approval", self.f.worker(PLAN))
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        self.assertEqual(self.saved()["completed_assets"], [BACKGROUND["path"]])
        self.assertFalse(self.saved()["remote_job"])
        expected = ["gen-image", "check task-11", "sign", "download"]
        self.assertEqual(self.calls(), expected)
        result = self.server.call_tool("genesis_generate_image", dict(
            prompt="Landscape", out_path=str(self.folder / "hub.png"), provider="external",
            kind="background", width=640, height=360))
        self.assertTrue(result["ok"], result)
        self.assertEqual(self.calls(), expected * 2)

    def test_typed_image_recovery_only_requotes_remaining_jobs(self):
        actor = dict(kind="sprite", path="textures/actor.png", prompt="Running player", frames=6)
        self.interrupt(dict(PLAN, assets=[*PLAN["assets"], actor]))
        self.background()
        self.status.write_text("image")
        result = self.f.worker(resume=True)
        self.assertIn("Already verified, no new charge: textures/stage.png", result["approval"])
        self.assertEqual(self.quote.call_args.args[0], [actor])
        self.assertEqual(self.calls(), ["gen-image", "check task-11", "sign", "download"])
        self.assertFalse(self.saved()["remote_job"] or self.f.models)
        with Image.open(self.project / BACKGROUND["path"]) as image:
            self.assertEqual(image.size, (640, 360))

    def test_completed_sheet_kept_until_final_validation_and_reprocessed_offline(self):
        from PIL import ImageDraw
        from test_studio_sheets import grid
        actor = dict(kind="sprite", path="textures/poses.png", prompt="Spinning gems", frames=4)
        self.status.write_text("image")
        sheet = grid(2, 2, "white")
        # A detached highlight is part of the first pose, not a third column.
        ImageDraw.Draw(sheet).rectangle((11, 51, 17, 57), fill="blue")
        sheet.save(self.artifact, "PNG")
        self.assertIn("approval", self.f.worker(dict(PLAN, assets=[actor, BACKGROUND])))
        with patch("studio_checks._check_asset_image", side_effect=ValueError("Rejected during local validation")):
            result = self.approve()
        self.assertTrue(result["check_original"], result)
        self.assertIn("Rejected during local validation", result["text"])
        self.assertNotIn("could not be downloaded", result["text"])
        record = self.saved()["source_image"]
        self.assertEqual(record["receipt"]["task_id"], "task-11")
        self.assertEqual(rev.digest(self.f.work / "original-image.png"), rev.digest(self.artifact))
        self.assertFalse((self.project / actor["path"]).exists())
        self.assertNotIn("original-image.png", rev.snapshot(self.project))
        previous = self.calls()
        self.quote.reset_mock()
        result = self.f.worker(resume=True)
        self.assertIn("Already verified, no new charge: textures/poses.png", result["approval"])
        self.assertEqual(self.calls(), previous)
        self.assertEqual(self.quote.call_args.args[0], [BACKGROUND])
        self.assertFalse(self.saved()["source_image"])
        self.assertEqual(self.saved()["task"]["asset_specs"][-1]["frame_width"], 64)
        with Image.open(self.project / actor["path"]) as image:
            self.assertEqual(image.size, (256, 64))

    def test_cached_low_contrast_effect_survives_worker_update_without_resubmission(self):
        from test_studio_sheets import faint_strip

        effect = dict(kind="sprite", role="effect", path="textures/glow.png", prompt="Fading glow", frames=6)
        self.status.write_text("image")
        faint_strip().save(self.artifact, "PNG")
        self.assertIn("approval", self.f.worker(dict(PLAN, assets=[effect, BACKGROUND])))
        # Reproduce a checkpoint from the old, fixed-threshold worker.
        with patch.object(asset_hub.studio_sheets, "_soft_matte", return_value=None):
            self.assertTrue(self.approve()["check_original"])
        previous = self.calls()
        self.quote.reset_mock()
        result = self.f.worker(resume=True)
        self.assertIn("Already verified, no new charge: textures/glow.png", result["approval"])
        self.assertEqual(self.calls(), previous)
        self.assertEqual(self.quote.call_args.args[0], [BACKGROUND])
        self.assertEqual(rev.digest(self.f.work / "original-image.png"), rev.digest(self.artifact))
        self.assertFalse(self.saved()["source_image"])
        self.assertEqual(self.saved()["task"]["asset_specs"][-1]["frames"], 6)
        with Image.open(self.project / effect["path"]) as image:
            self.assertEqual((image.mode, image.size), ("RGBA", (384, 64)))

    def test_ambiguous_download_retries_locally_then_needs_an_explicit_new_approval(self):
        from test_studio_sheets import grid
        actor = dict(kind="sprite", path="textures/actor.png", prompt="Bird", frames=3)
        self.interrupt(dict(PLAN, assets=[actor]))
        self.status.write_text("image")
        grid(2, 1).save(self.artifact, "PNG")
        failure = self.f.worker(resume=True)
        self.assertTrue(failure["check_original"], failure)
        self.assertEqual(self.saved()["source_image"]["receipt"]["task_id"], "task-11")
        self.assertIn("no pending asset quote", self.approve()["text"])
        review = self.f.worker(resume=True)
        self.assertIn("New submission for textures/actor.png", review["approval"])
        self.assertIn("original PNG", review["approval"])
        self.assertEqual(self.calls(), ["gen-image", "check task-11", "sign", "download"])
        self.assertFalse((self.project / actor["path"]).exists())
        self.assertTrue(self.saved()["source_image"])

    def test_changed_cached_image_is_not_accepted_or_replaced_automatically(self):
        from test_studio_sheets import grid
        actor = dict(kind="sprite", path="textures/actor.png", prompt="Bird", frames=3)
        self.status.write_text("image")
        grid(2, 1).save(self.artifact, "PNG")
        self.assertIn("approval", self.f.worker(dict(PLAN, assets=[actor])))
        self.assertTrue(self.approve()["check_original"])
        self.quote.reset_mock()
        grid(3, 1).save(self.f.work / "original-image.png")
        result = self.f.worker(resume=True)
        self.assertIn("Original image content changed", result["text"])
        self.quote.assert_not_called()
        self.assertFalse((self.project / actor["path"]).exists())
        self.assertEqual(self.calls(), ["gen-image", "check task-11", "sign", "download"])

    def test_output_resolution_and_download_failures_keep_original_job(self):
        self.status.write_text("image-no-link")
        self.assertIn("approval", self.f.worker(PLAN))
        result = self.approve()
        self.assertIn("Generation completed", result["text"])
        self.assertTrue(result["check_original"])
        self.assertEqual(self.calls(), ["gen-image", "check task-11", "sign"])
        self.quote.reset_mock()
        for status in ("image-other-task", "image-other-billing", "image-other-output",
                       "image-absent", "image-wrong-format", "image-insecure", "image-disconnect"):
            with self.subTest(status=status):
                self.status.write_text(status)
                start = len(self.calls())
                result = self.f.worker(resume=True)
                self.assertTrue(result["check_original"], result)
                self.assertEqual(self.saved()["remote_job"]["task_id"], "task-11")
                self.assertFalse((self.project / BACKGROUND["path"]).exists())
                self.assertNotIn("private-diagnostic", str((result, self.saved(), self.progress.call_args_list)))
                calls = ["check task-11"]
                if status in ("image-insecure", "image-disconnect"):
                    calls.append("sign")
                if status == "image-disconnect":
                    calls.append("download")
                    self.assertIn("could not be downloaded", result["text"])
                self.assertEqual(self.calls()[start:], calls)
        self.quote.assert_not_called()
        self.status.write_text("image")
        self.background()
        self.assertIn("0 credits", self.f.worker(resume=True)["approval"])
        self.assertEqual(self.calls().count("gen-image"), 1)

    def test_pending_unknown_and_complete_never_resubmit(self):
        self.assertTrue(self.interrupt()["can_local_background"])
        for status in ("2", "unknown", "mismatch"):
            self.status.write_text(status)
            result = self.f.worker(resume=True)
            self.assertTrue(result["check_original"], result)
            self.assertNotIn("private-diagnostic", str(result))
            self.assertFalse(self.f.models)
        self.assertIn("78%", str(self.progress.call_args_list))
        self.assertIn("no pending asset quote", self.approve()["text"])
        self.assertEqual(self.calls(), ["gen-image"] + ["check task-11"] * 3)
        self.status.write_text("4")
        self.background()
        result = self.f.worker(resume=True)
        self.assertIn("0 credits", result["approval"])
        self.assertFalse(self.f.models)
        with Image.open(self.project / BACKGROUND["path"]) as recovered:
            self.assertEqual(recovered.size, (640, 360))
        self.assertFalse(self.saved()["remote_job"])
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        self.assertEqual(len(self.f.models), 1)
        self.assertNotIn("task-11", self.f.models[0]["user"])
        self.assertEqual(self.calls(), ["gen-image"] + ["check task-11"] * 4 + ["detail", "download"])
        self.quote.assert_not_called()

    def test_changed_provider_blocks_status_and_terminal_failure_requires_approval(self):
        self.interrupt()
        with patch.dict(self.cfg, cmd=["other"]):
            self.assertTrue(self.f.worker(resume=True)["check_original"])
        self.quote.assert_not_called()
        self.assertEqual(self.calls(), ["gen-image"])
        self.status.write_text("5")
        result = self.f.worker(resume=True)
        self.assertTrue(result["can_local_background"])
        self.assertFalse(result["check_original"])
        self.quote.assert_not_called()
        review = self.f.worker(resume=True)
        self.assertIn("New submission", review["approval"])
        self.assertNotIn("LOCAL background", review["approval"])
        self.assertFalse(self.saved()["remote_job"])
        self.assertEqual(self.calls(), ["gen-image", "check task-11"])
        self.quote.assert_called_once()

    def test_local_process_timeout_collects_last_receipt_before_cleanup(self):
        self.assertIn("approval", self.f.worker(PLAN))
        with patch.object(runner, "time") as clock, patch.object(subprocess, "Popen") as launch:
            clock.monotonic.side_effect = [0, 0, runner.IMAGE_SECONDS, runner.IMAGE_SECONDS]
            proc = launch.return_value.__enter__.return_value
            proc.poll.return_value = None

            def communicate(timeout=None):
                if timeout is not None:
                    state = Path(launch.call_args.args[0][5])
                    state.write_text(json.dumps(dict(stage="image", task_id="late-42", project_id=9,
                                                     asset_id=23, progress=60, raw="private-diagnostic")))
                    raise subprocess.TimeoutExpired("cli", timeout)
                return b"", b""

            proc.communicate.side_effect = communicate
            result = self.approve()
            proc.kill.assert_called_once()
            launch.assert_called_once()
        self.assertIn("Local CLI time limit", result["text"])
        self.assertTrue(result["check_original"])
        self.assertEqual(self.saved()["remote_job"]["task_id"], "late-42")
        self.assertNotIn("private-diagnostic", str((self.saved(), self.progress.call_args_list, result)))

    def test_failed_model_can_only_be_quoted_until_approved_again(self):
        self.f.request.update(external_3d=True)
        self.interrupt(dict(PLAN, assets=[dict(HERO, rig=False)]))
        self.status.write_text("5")
        self.assertIn("New submission", self.f.worker(resume=True)["approval"])
        self.assertEqual(self.calls(), ["gen-3d", "check task-11"])

    def test_bad_completed_artifact_can_be_replaced_after_review(self):
        self.interrupt()
        self.status.write_text("4")
        self.artifact.write_bytes(b"not a PNG")
        result = self.f.worker(resume=True)
        self.assertTrue(result["can_local_background"])
        self.assertFalse(result["check_original"])
        self.assertFalse((self.project / BACKGROUND["path"]).exists())
        self.assertIn("New submission", self.f.worker(resume=True)["approval"])
        self.assertEqual(self.calls(), ["gen-image", "check task-11", "detail", "download"])

    def test_explicit_local_choice_needs_separate_consent(self):
        self.assertEqual(self.f.worker(local_background=1)["kind"], "error")
        self.interrupt()
        self.assertEqual(self.approve(local_background=True)["kind"], "error")
        result = self.f.worker(resume=True, local_background=True)
        self.assertIn("LOCAL background", result["approval"])
        self.assertFalse((self.project / BACKGROUND["path"]).exists())
        self.assertTrue(self.approve(fixture.DISCONNECT)["resumable"])
        self.assertEqual(self.calls(), ["gen-image"])
        self.assertFalse(self.saved()["remote_job"])
        self.assertEqual(self.saved()["task"]["asset_specs"][-1]["provider"], "procedural")
        self.quote.assert_not_called()

    def test_concept_cannot_be_replaced_by_a_background(self):
        self.f.request.update(external_3d=True, auto_rig=True)
        result = self.interrupt(dict(PLAN, assets=[CONCEPT, dict(HERO, image=CONCEPT["path"])]))
        self.assertFalse(result["can_local_background"])
        self.assertEqual(self.f.worker(resume=True, local_background=True)["kind"], "error")
        self.assertEqual(self.saved()["remote_job"]["task_id"], "task-11")
        self.quote.assert_not_called()

    def test_rig_resumes_using_second_task_id_without_model_resubmission(self):
        self.f.request.update(image_provider="procedural", external_3d=True, auto_rig=True)
        result = self.interrupt(dict(PLAN, assets=[HERO]), "rig-22")
        self.assertFalse(result["can_local_background"])
        self.status.write_text("4")
        shutil.copyfile(MODELS / "genesis_humanoid.glb", self.artifact)
        result = self.f.worker(resume=True)
        self.assertIn("0 credits", result["approval"])
        self.assertTrue(self.saved()["task"]["asset_specs"][-1]["rigged"])
        self.assertEqual(self.calls(), ["gen-3d", "check rig-22", "detail", "download", "local clips"])
        self.quote.assert_not_called()

    def test_recovered_glb_keeps_assembly_and_only_other_model_is_requoted(self):
        self.f.request.update(external_3d=True)
        first = dict(kind="model", path="models/frame.glb", prompt="Empty frame without a wheel",
                     parts=["frame"], anchor="Axle", face_camera=True)
        second = dict(kind="model", path="models/wheel.glb", prompt="Single wheel", parts=["wheel"])
        self.interrupt(dict(PLAN, assets=[first, second]))
        self.status.write_text("4")
        shutil.copyfile(MODELS / "webgpu_validation.glb", self.artifact)
        result = self.f.worker(resume=True)
        self.assertIn("Already verified, no new charge: models/frame.glb", result["approval"])
        self.assertIn("Owns: wheel", result["approval"])
        self.assertEqual(self.quote.call_args.args[0], [second])
        saved = self.saved()
        self.assertEqual(saved["pending_assets"], [second])
        for key in ("parts", "anchor", "face_camera"):
            self.assertEqual(saved["task"]["asset_specs"][-1][key], first[key])
        self.assertEqual(self.calls(), ["gen-3d", "check task-11", "detail", "download"])

    def test_legacy_checkpoint_quotes_only_models_and_preserves_audio(self):
        del self.f.request["local_background"]
        self.f.request.update(external_3d=True)
        models = [dict(kind="model", path=f"models/{fruit}.glb", prompt=fruit) for fruit in ("apple", "pear", "plum")]
        plan = dict(PLAN, assets=[*PLAN["assets"], *(dict(m, parts=[m["prompt"]]) for m in models)])
        self.assertIn("approval", self.f.worker(plan))
        audio = self.project / "audio/star.wav"
        before = rev.digest(audio)
        legacy = json.loads(self.checkpoint.read_text())
        for key in ("remote_job", "failed_asset", "local_background"):
            del legacy["draft"][key]
        for item in legacy["draft"]["pending_assets"]:
            item.pop("parts", None)  # The original worker did not collect physical part IDs.
        legacy["draft"]["asset_approval"] = ""
        self.checkpoint.write_text(rev.dump(legacy))
        self.quote.reset_mock()
        review = self.f.worker(resume=True)
        self.assertIn("LOCAL background: textures/stage.png (0 credits)", review["approval"])
        self.assertEqual(self.quote.call_args.args[0], models)
        self.assertFalse(self.f.models or (self.project / BACKGROUND["path"]).exists())

        def render(name, args):
            if name == "genesis_generate_3d_asset":
                shutil.copyfile(MODELS / "webgpu_validation.glb", args["out_glb"])
                return dict(ok=True, provider="external")
            return self.render(name, args)

        self.f.server.call_tool.side_effect = render
        result = self.approve(fixture.DISCONNECT)
        self.assertTrue(result["resumable"], result)
        self.assertFalse(self.saved()["pending_assets"])
        self.assertEqual(len(self.saved()["completed_assets"]), 4)
        self.assertEqual(rev.digest(audio), before)
        self.assertEqual(self.f.tools.count("genesis_generate_audio"), 1)
        self.assertFalse((self.folder / "calls").exists() or self.f.root.exists())

    def test_deadline_pause_does_not_mark_an_unsubmitted_background_as_failed(self):
        del self.f.request["local_background"]
        self.assertIn("approval", self.f.worker(PLAN))
        with patch.object(runner, "time_limit", return_value=3600):
            result = self.approve()
        self.assertIn("Paused before", result["text"])
        self.assertFalse(result["can_local_background"])
        self.assertNotIn("LOCAL background", self.f.worker(resume=True)["approval"])
        self.assertFalse((self.folder / "calls").exists())
