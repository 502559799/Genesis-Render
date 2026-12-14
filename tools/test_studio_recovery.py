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
    if capability_kind != "model.before.rig":
        raise RuntimeError("provider timed out private-diagnostic")

def main(args):
    trace(args[0])
    if "--rig" in args:
        _submit_and_poll(9, "model.before.rig")
        _submit_and_poll(9, "tripo3d.rigging")
    _submit_and_poll(9, "art" if args[0] == "gen-image" else "model")

def get_access_token():
    return "fake"

def _http_json(path, body, **kwargs):
    if path == "/api/v1/cli/tasks/get":
        task_id = json.loads(body["request_json"])["TaskID"]
        assert body["project_id"] == 9
        trace("check " + task_id)
        status = (here / "status").read_text()
        if status == "unknown":
            raise RuntimeError("private-diagnostic")
        if status == "mismatch":
            return {"Task": {"TaskID": "unrelated", "Status": 4}}
        return {"Task": {"TaskID": task_id, "Status": int(status), "Progress": 78}}
    assert path == "/api/v1/cli/assets/detail" and body == {"asset_id": 23}
    trace("detail")
    return {"asset": {"artifacts": [{"status": "success", "url": "https://fixture.invalid/artifact"}]}}

def download(url, timeout):
    assert url == "https://fixture.invalid/artifact"
    trace("download")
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
        image = Image.new("RGB", (1280, 720), "navy")
        image.paste("cyan", (30, 50, 120, 700))
        image.save(self.artifact, format="PNG")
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

    def test_legacy_checkpoint_quotes_only_models_and_preserves_audio(self):
        del self.f.request["local_background"]
        self.f.request.update(external_3d=True)
        models = [dict(kind="model", path=f"models/{fruit}.glb", prompt=fruit) for fruit in ("apple", "pear", "plum")]
        plan = dict(PLAN, assets=[*PLAN["assets"], *models])
        self.assertIn("approval", self.f.worker(plan))
        audio = self.project / "audio/star.wav"
        before = rev.digest(audio)
        legacy = json.loads(self.checkpoint.read_text())
        for key in ("remote_job", "failed_asset", "local_background"):
            del legacy["draft"][key]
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
