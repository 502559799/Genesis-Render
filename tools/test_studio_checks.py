"""Run with GENESIS_STUDIO_GPU=metal to include real Player and four-backend checks."""

import base64
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from unittest.mock import Mock, patch

from PIL import Image

if __package__:
    from .genesis_mcp_server import GenesisMcpServer
    from .genesis_pack import read_package
    from .studio_checks import generate_assets, verify
else:
    from genesis_mcp_server import GenesisMcpServer
    from genesis_pack import read_package
    from studio_checks import generate_assets, verify

import studio_agent


class StudioChecksTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.project = self.work / "project"
        self.project.mkdir()
        (self.project / "genesis.project.json").write_text(json.dumps({
            "archetype": "2d_arcade", "entry_scene": "scenes/main.scene.json",
        }))
        self.server = GenesisMcpServer()
        self.addCleanup(self.server.shutdown)
        self.progress = []

    def test_reject_untrusted_inputs_before_mcp(self):
        server = Mock()
        for actions in (
            None, {}, [None], [{"type": "bridge", "method": "reset"}],
            [{"type": "wait", "frames": 2, "path": "x"}], [{"type": "wait", "frames": True}],
            [{"type": "press", "key": "a", "duration_ms": 100000}],
            [{"type": "press", "key": "../file"}], [{"type": "click_button", "id": "/tmp/data"}],
            [{"type": "click", "x": 640, "y": 0}], [{"type": "click", "x": 0, "y": float("nan")}],
            [{"type": "click", "x": "640", "y": 180}], [{"type": "click", "x": 0, "y": 360.0}],
            [{"type": "click", "x": -1, "y": 0}], [{"type": "click", "x": 0.5, "y": 0.5}],
            [{"type": "click", "x": True, "y": 0}], [{"type": "click", "x": "320px", "y": 0}],
            [{"type": "click", "x": float("inf"), "y": 0}], [{"type": "click", "y": 180}],
            [{"type": "wait", "frames": 181}], [{"type": "press", "key": "d", "frames": 180}] * 2,
            [{"type": "wait", "frames": 1}] * 25,
        ):
            with self.subTest(actions=actions), self.assertRaises(ValueError):
                verify(server, self.project, self.work, "metal", actions, self.progress.append)
        server.call_tool.assert_not_called()

    def test_playtest_failures_close_session(self):
        opened = {"ok": True, "session_id": "session", "snapshot": {"score": 0}}
        ok = {"ok": True}
        error = {"ok": True, "script_errors": ["/Users/private/draft/main.lua:8: bad call API_KEY=hidden"]}
        for responses, cause in (
            ([{**opened, "snapshot": None}], "snapshot"),
            ([{**opened, **error}], "main.lua:8: bad call"),
            ([opened, ok, opened], "unchanged"),
            ([opened, ok, {**ok, "snapshot": {"score": 1}}, ok, error], "main.lua:8: bad call"),
            ([opened, ok, {**ok, "snapshot": {"score": 1}}, {**ok, "is_blank": True}, ok], "blank"),
        ):
            server = Mock()
            server.call_tool.side_effect = [ok, *responses, ok]
            with self.subTest(cause=cause), self.assertRaisesRegex(ValueError, cause) as caught:
                verify(server, self.project, self.work, "metal", [], self.progress.append)
            self.assertNotIn("private", str(caught.exception))
            self.assertNotIn("hidden", str(caught.exception))
            server.call_tool.assert_called_with("genesis_playtest_close", {"session_id": "session"})
            self.assertFalse((self.work / "preview.png").exists())

    def test_package_replay_is_isolated_and_required(self):
        actions = [{"type": "click", "x": 320, "y": 190}]
        played = []
        captures = []
        failure = "script"

        def respond(name, args):
            if name == "genesis_playtest_open":
                if "package" in args:
                    self.assertNotIn("project", args)
                    self.assertEqual(list(Path(args["asset_root"]).iterdir()), [Path(args["package"])])
                else:
                    self.assertNotEqual(Path(args["project"]), self.project)
                    (Path(args["project"]) / ".genesis_save").mkdir()
                return dict(ok=True, session_id="session", snapshot={"score": 0})
            if name == "genesis_playtest_act":
                played.append(args["actions"])
                if len(played) == 2 and failure == "script":
                    return dict(ok=True, script_errors=["broken package script"])
            if name == "genesis_playtest_inspect":
                different = failure == "state" or (failure == "follow-state" and len(captures) == 4)
                return dict(ok=True, frame=30, snapshot={"score": 1, "custom": len(played) if different else 1})
            if name == "genesis_playtest_capture":
                captures.append(args.get("frame"))
                image = Image.new("RGB", (16, 16))
                image.putpixel((0, 0), (255, 255, 255))
                if len(captures) == 4 and failure in ("drift", "area", "small"):
                    color, edge = {"drift": (16, 16), "area": (40, 8), "small": (4, 16)}[failure]
                    image.paste((color, 0, 0), (0, 1, edge, 16))
                image.save(args["path"])
                number = 30 if len(captures) == 4 and failure == "stalled" else args.get("frame", 30)
                return dict(ok=True, is_blank=False, frame=number)
            if name == "genesis_pack_gpkg":
                self.assertFalse((Path(args["project"]) / ".genesis_save").exists())
                Path(args["output"]).write_bytes(b"fixture")
            if name == "genesis_bench_evaluate":
                return dict(ok=True, score=84 if failure == "score" else 95,
                            dimensions={"backend_parity": {"passed": failure != "parity"}})
            return dict(ok=True)

        server = Mock()
        server.call_tool.side_effect = respond
        for failure, cause in (("script", "Package replay: Player: broken package script"),
                               ("state", "Package replay: Gameplay state differs"),
                               ("stalled", "Package replay: Player did not reach"),
                               ("follow-state", "Package replay: Gameplay state differs after capture 2"),
                               ("drift", "Package replay: Visual mismatch at capture 2"),
                               ("area", "Package replay: Visual mismatch at capture 2"),
                               ("score", "Bench: 84/100"), ("parity", "Bench: 95/100")):
            played.clear()
            captures.clear()
            with self.subTest(failure=failure), self.assertRaisesRegex(ValueError, cause):
                verify(server, self.project, self.work, "metal", actions, self.progress.append, benchmark=True)
            self.assertEqual(played, [actions, actions])
            self.assertEqual(list(self.work.iterdir()), [self.project])
        failure = "small"
        played.clear()
        captures.clear()
        result = verify(server, self.project, self.work, "metal", actions, self.progress.append)
        self.assertEqual(captures, [None, 35, None, 35])
        self.assertEqual(played, [actions, actions])
        self.assertEqual(result["visual_checks"]["frames_checked"], 2)
        self.assertEqual(result["visual_checks"]["package_frame_delta"], 3.75)
        self.assertFalse((self.work / "preview.follow.png").exists())

    def test_matching_counts_cannot_hide_swapped_or_disappearing_ui_art(self):
        (self.project / "scenes").mkdir(exist_ok=True)
        (self.project / "scenes/main.scene.json").write_text('{"entities":[]}')
        (self.project / "textures").mkdir(exist_ok=True)
        for name in ("a.png", "b.png"):
            Image.new("RGB", (16, 16), "red").save(self.project / "textures" / name)

        def respond(name, args):
            nonlocal package, follow
            if name == "genesis_playtest_open":
                package, follow = "package" in args, False
                return dict(ok=True, session_id="test", snapshot={"score": 0})
            if name == "genesis_playtest_capture":
                follow = "frame" in args
                image = Image.new("RGB", (32, 32))
                image.paste("red" if swap or not follow else "blue", (0, 0, 16, 16))
                image.save(args["path"])
                return dict(ok=True, is_blank=False, frame=args.get("frame", 10))
            if name == "genesis_playtest_inspect":
                label = "textures/b.png" if package and follow else "textures/a.png"
                widget = dict(kind="image", label=label, x=0, y=0, w=16, h=16, uv=[0, 0, 1, 1], tint=[1]*4)
                return dict(ok=True, screen_sprites=[], ui_widgets=[widget], snapshot={"score": 1})
            if name == "genesis_pack_gpkg":
                Path(args["output"]).write_bytes(b"fixture")
            return dict(ok=True)

        package = follow = False
        server = Mock()
        server.call_tool.side_effect = respond
        for swap, error in ((False, "No generated sprite"), (True, "Package replay: Visible PNG assets differ")):
            with self.subTest(swap=swap), self.assertRaisesRegex(ValueError, error):
                verify(server, self.project, self.work, "metal", [], self.progress.append,
                       required={"sprite": {"textures/a.png", "textures/b.png"}})
            server.call_tool.assert_called_with("genesis_playtest_close", {"session_id": "test"})
            self.assertEqual(list(self.work.iterdir()), [self.project])

    def test_assets_are_local_and_exclusive(self):
        requests = [
            dict(kind="sprite", path="textures/gem.png", prompt="gold coin", frames=4),
            dict(kind="background", path="textures/sky.png", prompt="neon"),
            dict(kind="sfx", path="audio/get.wav", preset="coin"),
            dict(kind="bgm", path="audio/theme.wav"),
        ]
        with patch.dict(os.environ, GENESIS_IMAGE_PROVIDER="external", GENESIS_IMAGE_API_URL="invalid",
                        GENESIS_IMAGE_API_KEY="dummy"), patch("urllib.request.urlopen") as network, \
                patch("genesis_asset_hub._load_external_provider_cfg") as external:
            paths = generate_assets(self.server, self.project, requests, self.progress.append)
            network.assert_not_called()
            external.assert_not_called()
        self.assertEqual(paths, [spec["path"] for spec in requests])
        with Image.open(self.project / paths[0]) as sheet:
            self.assertEqual(sheet.size, (256, 64))
        for path in paths[2:]:
            self.assertEqual((self.project / path).read_bytes()[:4], b"RIFF")
        with self.assertRaises(ValueError):
            generate_assets(self.server, self.project, requests, self.progress.append)
        self.assertFalse((self.project / ".genesis-studio").exists())

    def test_asset_bounds_and_links(self):
        server = Mock()
        good = dict(kind="sprite", path="textures/icon.png")
        for request in ([good] * 5, [good, good], [dict(good, path="textures/../x.png")],
                        [dict(good, frames=999)], [dict(good, frames=False)], [dict(good, provider="external")],
                        [dict(good, prompt="x" * 241)], [dict(kind="sfx", path="audio/a.wav", preset="../x")]):
            with self.subTest(request=request), self.assertRaises(ValueError):
                generate_assets(server, self.project, request, self.progress.append)
        (self.project / "textures").symlink_to(self.work, target_is_directory=True)
        with self.assertRaises(ValueError):
            generate_assets(server, self.project, [good], self.progress.append)
        server.call_tool.assert_not_called()
        self.assertFalse((self.work / "icon.png").exists())

    @patch.object(studio_agent, "report")
    @patch.object(studio_agent, "ask")
    def test_model_asset_names_are_normalized_before_generation(self, ask, report):
        assets = [dict(kind="sfx", path="res://audio/sfx/round start.ogg", preset="click"),
                  dict(kind="sfx", path="end.WAV"), dict(kind="sfx"),
                  dict(kind="sprite", path="./textures/ui/hero icon.png")]
        design, paths = studio_agent.prepare_assets(
            self.server, self.project, "Play `res://audio/sfx/round start.ogg` then end.WAV.", assets)
        ask.assert_not_called()
        self.assertEqual(paths, ["audio/round_start.wav", "audio/end.wav", "audio/sfx_3.wav", "textures/hero_icon.png"])
        self.assertEqual(design, "Play `audio/round_start.wav` then audio/end.wav.")
        for path in paths[:3]:
            self.assertEqual((self.project / path).read_bytes()[:4], b"RIFF")
        self.assertTrue((self.project / paths[3]).is_file())

    @patch.object(studio_agent, "report")
    @patch.object(studio_agent, "ask")
    def test_model_repair_precedes_all_asset_writes(self, ask, report):
        good = dict(kind="sfx", path="audio/win.wav", preset="victory")
        ask.side_effect = [dict(design="Retry", assets=[good, dict(good, path="win.ogg")]),
                           dict(design="Corrected", assets=[good])]
        result = studio_agent.prepare_assets(self.server, self.project, "Initial", [good, dict(good, preset="invalid")])
        self.assertIn("Unknown sound preset", ask.call_args_list[0].args[1]["diagnostic"])
        self.assertIn("Duplicate asset path", ask.call_args_list[1].args[1]["diagnostic"])
        self.assertEqual(result, ("Corrected", ["audio/win.wav"]))
        self.assertTrue((self.project / "audio/win.wav").is_file())

    @patch.object(studio_agent, "report")
    @patch.object(studio_agent, "ask")
    def test_asset_repairs_are_bounded_and_only_for_bad_plans(self, ask, report):
        server = Mock()
        for path in ("../escape.wav", "/tmp/escape.wav", "audio/../escape.wav", "res://../escape.wav",
                     "file:///tmp/escape.wav", "audio\\escape.wav"):
            ask.reset_mock()
            bad = [dict(kind="sfx", path=path)]
            ask.return_value = dict(design="Invalid", assets=bad)
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, "after two repairs"):
                studio_agent.prepare_assets(server, self.project, "Bad path", bad)
            self.assertEqual(ask.call_count, 2)
        server.call_tool.assert_not_called()
        ask.reset_mock()
        server.call_tool.return_value = dict(ok=False, error="generator unavailable")
        with self.assertRaisesRegex(ValueError, "generator unavailable"):
            studio_agent.prepare_assets(server, self.project, "Valid", [dict(kind="sfx", path="audio/ok.wav")])
        ask.assert_not_called()

    def test_oversized_batch_is_not_published(self):
        def generate(name, args):
            with Path(args["out_wav"]).open("wb") as audio:
                audio.truncate(5 * 1024 * 1024)
            return {"ok": True}
        server = Mock()
        server.call_tool.side_effect = generate
        assets = [dict(kind="bgm", path=f"audio/{i}.wav") for i in range(2)]
        with self.assertRaisesRegex(ValueError, "8 MiB"):
            generate_assets(server, self.project, assets, self.progress.append)
        self.assertFalse((self.project / "audio").exists())

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in local HTTP + GPU test")
    def test_loopback_model(self):
        """Exercise the real Editor LlmClient wire format without a provider account."""
        calls = []
        builds = []

        class Model(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                messages = body["messages"]
                task = json.loads(messages[-1]["content"])
                calls.append((self.path, body["model"], task["request"], "api" in task))
                if "api" not in task:
                    answer = {"design": "Survive waves for 17 points per second. Play audio/ui/start sound.mp3.",
                              "archetype": "2d_top_down",
                              "assets": [{"kind": "sfx", "path": "audio/ui/start sound.mp3", "preset": "click"}]}
                else:
                    builds.append(task)
                    answer = {"summary": "每秒奖励 17 分", "edits": [{
                        "path": "scripts/main.lua", "old": "math.floor(elapsed) * cfg.points",
                        "new": "math.floor(elapsed) * 17"}]}
                data = json.dumps({"choices": [{"message": {"role": "assistant", "content": json.dumps(answer)}}]})
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.end_headers()
                self.wfile.write(data.encode())

        binary = Path(__file__).resolve().parents[1] / "build/bin/genesis_agent_tests"
        with HTTPServer(("127.0.0.1", 0), Model) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                env = dict(os.environ, HOME=str(self.work), GENESIS_STUDIO_PYTHON=sys.executable,
                           no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
                subprocess.run([binary, "--test-local-http", str(server.server_port)], check=True, env=env, timeout=90)
            finally:
                server.shutdown()
                thread.join()
        self.assertEqual(calls, [("/v1/chat/completions", "studio-test", "每秒奖励 17 分", api)
                                 for api in (False, True)])
        self.assertEqual(builds[0]["generated_assets"], ["audio/start_sound.wav"])
        self.assertIn("audio/start_sound.wav", builds[0]["resources"])
        self.assertIn("audio/start_sound.wav", builds[0]["files"]["GAME_DESIGN.md"])

    def run_stream(self, mode):
        """A real chunked connection: never finish HTTP for a terminal SSE event."""
        calls, closed = [], []

        class Model(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def reject(self, status, data=b""):
                self.send_response(status)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def chunk(self, data):
                self.wfile.write(b"%x\r\n" % len(data) + data + b"\r\n")
                self.wfile.flush()

            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if mode not in ("chat-stream", "vision-chat"):
                    if self.path.endswith("/chat/completions"):
                        return self.reject(404)
                    if not body.get("stream"):
                        return self.reject(400, b'{"error":{"message":"Stream must be set to true"}}')
                content = (body.get("input") or body["messages"])[-1]["content"]
                if isinstance(content, list):
                    task = json.loads(content[0]["text"])
                    task["parts"] = content
                else:
                    task = json.loads(content)
                calls.append(task)
                self.close_connection = True
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                plan = {"design": "Test round", "archetype": "2d_top_down",
                        "assets": [{"kind": "sfx", "path": "audio/start.wav", "preset": "click"}]}
                edit = {"summary": "17 points", "edits": [{"path": "scripts/main.lua",
                        "old": "math.floor(elapsed) * cfg.points", "new": "math.floor(elapsed) * 17"}]}
                if mode == "resume-hud":
                    plan.update(archetype="3d_physics_arcade", implementation_steps=2)
                    if task.get("phase") == "core":
                        edit["edits"][0].update(old="state.score + studio.points", new="state.score + 17")
                    else:
                        edit["edits"][0].update(old="Score: %d", new="Jump bonus: %d")
                answer = json.dumps(edit if "api" in task else plan)
                if "parts" in task:
                    answer = json.dumps(dict(visual=91, brief_match=86, issues=[], unverified=["input latency"]))
                delta = b'data: {"type":"response.output_text.delta","delta":"partial"}\n\n'
                if mode in ("first", "idle"):
                    if mode == "idle":
                        self.chunk(delta)
                    # Neither keepalives nor model lifecycle events count as output.
                    self.connection.settimeout(.12)
                    deadline = time.monotonic() + 7
                    while time.monotonic() < deadline:
                        try:
                            self.chunk(b': heartbeat\n\ndata: {"type":"response.in_progress"}\n\n')
                            if not self.connection.recv(1):
                                break
                        except TimeoutError:
                            continue
                        except (BrokenPipeError, ConnectionResetError):
                            break
                    return
                if (mode == "truncated" or (mode == "resume" and len(calls) == 2)
                        or (mode == "resume-hud" and len(calls) == 3)):
                    # Valid JSON deltas, clean HTTP EOF, but NO terminal SSE event.
                    self.chunk(b'data: ' + json.dumps({"type": "response.output_text.delta",
                                                      "delta": answer}).encode() + b"\n\n")
                    self.wfile.write(b"0\r\n\r\n")
                    return
                if mode in ("response.failed", "response.incomplete", "error"):
                    self.chunk(delta + b'event: ' + mode.encode() + b'\ndata: {"message":"private-diagnostic"}\n\n')
                elif mode in ("chat-stream", "vision-chat"):
                    event = {"choices": [{"delta": {"content": answer}}]}
                    self.chunk(b"data: " + json.dumps(event).encode() + b"\n\ndata: [DONE]\n\n")
                else:
                    if mode == "stream" and len(calls) == 1:
                        # Verify visible progress before completion, UTF-8 split in the
                        # middle of a character, CRLF, event: and multi-line data:.
                        self.chunk(b': ping\r\n\r\ndata: {"type":"response.created",'
                                   b'"response":{"model":"studio-returned"}}\r\n\r\n')
                        prefix = 'event: response.output_text.delta\r\ndata: {\r\ndata: "delta":"星轨"}\r\n\r\n'.encode()
                        pos = prefix.index("星".encode()) + 1
                        for part in (prefix[:pos], prefix[pos:-1], prefix[-1:]):
                            self.chunk(part)
                        threading.Event().wait(.35)
                    done = {"type": "response.completed", "response": {"output_text": answer}}
                    self.chunk(b"data: " + json.dumps(done).encode() + b"\n\n")
                # Omit the final 0 chunk and watch the client close the socket.
                start = time.monotonic()
                self.connection.settimeout(7)
                try:
                    self.connection.recv(1)
                except ConnectionResetError:
                    pass
                closed.append(time.monotonic() - start)

        binary = Path(__file__).resolve().parents[1] / "build/bin/genesis_agent_tests"
        with HTTPServer(("127.0.0.1", 0), Model) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                env = dict(os.environ, HOME=str(self.work), GENESIS_STUDIO_PYTHON=sys.executable,
                           GENESIS_STUDIO_MODEL_TIMEOUT="4", GENESIS_STUDIO_IDLE_TIMEOUT="1",
                           GENESIS_STUDIO_FIRST_TEXT_TIMEOUT="1" if mode == "first" else "4",
                           no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
                result = subprocess.run([binary, "--test-local-http", str(server.server_port), mode],
                                        env=env, timeout=60, text=True, capture_output=True)
            finally:
                server.shutdown()
                thread.join()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("private-diagnostic", result.stdout + result.stderr)
        self.assertNotIn("local-fixture-only", result.stdout + result.stderr)
        for delay in closed:
            self.assertLess(delay, 2, "client waited for HTTP EOF after a terminal event")
        return calls, closed, result.stdout

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real HTTP + GPU test")
    def test_stream_finished_before_http_eof(self):
        for mode in ("stream", "chat-stream"):
            with self.subTest(mode=mode):
                calls, closed, _ = self.run_stream(mode)
                self.assertEqual([("api" in task) for task in calls], [False, True])
                self.assertEqual(len(closed), 2)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in local HTTP + GPU test")
    def test_review_sends_only_verified_frame(self):
        for mode in ("vision-chat", "vision"):
            with self.subTest(mode=mode):
                calls, _, _ = self.run_stream(mode)
                self.assertEqual(["parts" in c for c in calls], [False, False, True])
                self.assertEqual(set(calls[-1]), {"request", "design", "parts"})
                text, image = calls[-1]["parts"]
                url = image["image_url"]
                if mode == "vision-chat":
                    self.assertEqual((text["type"], image["type"]), ("text", "image_url"))
                    url = url["url"]
                else:
                    self.assertEqual((text["type"], image["type"]), ("input_text", "input_image"))
                prefix, png = url.split(",", 1)
                self.assertEqual(prefix, "data:image/png;base64")
                with Image.open(io.BytesIO(base64.b64decode(png, validate=True))) as shot:
                    self.assertEqual((shot.size, shot.format), ((640, 360), "PNG"))

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real HTTP + GPU test")
    def test_stream_resume_build_only(self):
        calls, closed, _ = self.run_stream("resume")
        self.assertEqual([("api" in task) for task in calls], [False, True, True])
        self.assertEqual(calls[1]["generated_assets"], ["audio/start.wav"])
        self.assertEqual(calls[1], calls[2])
        self.assertEqual(len(closed), 2)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real HTTP + GPU test")
    def test_stream_resume_3d_hud_only(self):
        calls, closed, _ = self.run_stream("resume-hud")
        self.assertEqual([task.get("phase") for task in calls], [None, "core", "hud", "hud"])
        self.assertIn("state.score + 17", calls[2]["files"]["scripts/main.lua"])
        self.assertEqual(calls[2], calls[3])
        self.assertEqual(len(closed), 3)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in local HTTP test")
    def test_stream_heartbeat_and_incomplete_responses(self):
        for mode, reason in (("first", "waiting for the first model text"),
                             ("idle", "idle timeout"), ("truncated", "without a complete response"),
                             ("response.failed", "failed or incomplete"), ("error", "failed or incomplete"),
                             ("response.incomplete", "failed or incomplete")):
            with self.subTest(mode=mode):
                calls, _, output = self.run_stream(mode)
                self.assertIn(reason, output)
                self.assertEqual(len(calls), 1)
                if mode == "idle":
                    self.assertIn("7 chars", output)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in local HTTP test")
    def test_model_transport_failures(self):
        """Do not charge for another POST when a reply is lost, rejected, delayed or cancelled."""
        class Model(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_POST(self):
                self.rfile.read(int(self.headers["Content-Length"]))
                self.server.calls += 1
                mode = self.server.mode
                if mode in ("timeout", "cancel"):
                    self.connection.settimeout(12)
                    self.connection.recv(1)  # Wait for the client to abort its pending transfer.
                    return
                if mode == "disconnect" and self.server.calls == 1:
                    plan = json.dumps({"design": "Test round", "archetype": "2d_top_down"})
                    data = json.dumps({"choices": [{"message": {"content": plan}}]}).encode()
                elif mode == "disconnect":
                    return
                else:
                    data = b'{"error":{"message":"private-provider-diagnostic"}}'
                self.send_response(mode if isinstance(mode, int) else 200)
                self.send_header("Content-Length", str(len(data) + (100 if mode == "partial" else 0)))
                self.end_headers()
                self.wfile.write(data)

        binary = Path(__file__).resolve().parents[1] / "build/bin/genesis_agent_tests"
        with HTTPServer(("127.0.0.1", 0), Model) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                for mode, expected in (("disconnect", "Gameplay generation: Connection closed"),
                                       ("partial", "Game design: Connection closed"),
                                       (401, "HTTP 401: Check model credentials"),
                                       (429, "HTTP 429: Rate limit"), (503, "HTTP 503"),
                                       ("timeout", "Game design: Model response timed out"),
                                       ("cancel", "Draft cancelled")):
                    with self.subTest(mode=mode):
                        server.mode, server.calls = mode, 0
                        env = dict(os.environ, HOME=str(self.work), GENESIS_STUDIO_PYTHON=sys.executable,
                                   GENESIS_STUDIO_MODEL_TIMEOUT="4" if mode == "timeout" else "30",
                                   no_proxy="127.0.0.1", NO_PROXY="127.0.0.1")
                        result = subprocess.run([binary, "--test-local-http", str(server.server_port), str(mode)],
                                                check=True, env=env, timeout=20, text=True, capture_output=True)
                        self.assertEqual(server.calls, 2 if mode == "disconnect" else 1)
                        self.assertIn(expected, result.stdout)
                        self.assertNotIn("HTTP 0", result.stdout)
                        self.assertNotIn("private-provider-diagnostic", result.stdout + result.stderr)
                        self.assertNotIn("local-fixture-only", result.stdout + result.stderr)
                        if mode != "cancel":
                            self.assertRegex(result.stdout, r"request [12], \d+ ms")
            finally:
                server.shutdown()
                thread.join()

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real GPU test")
    @patch.object(studio_agent, "report")
    @patch.object(studio_agent, "ask")
    def test_3d_click_repair_and_package_replay(self, ask, report):
        work = self.work / "scratch"
        work.mkdir()
        request = dict(op="generate", new=True, template="3d_physics_arcade",
                       prompt="Click to jump", backend=os.environ["GENESIS_STUDIO_GPU"], benchmark=True)
        ask.side_effect = [
            dict(archetype=request["template"], design="A click makes the cube jump."),
            dict(summary="Click to jump", edits=[dict(path="scripts/main.lua", old='input:keyPressed("space")',
                 new='input:keyPressed("space") or input:mousePressed(0)')],
                 actions=[dict(type="click", x=640, y=360)]),
            dict(actions=[dict(type="click", x=320, y=180)]),
        ]
        dest = self.work / "jump"
        draft = studio_agent.prepare(request, dest, work, self.server)
        self.assertEqual([call.kwargs["stage"] for call in ask.call_args_list],
                         ["Game design", "Gameplay generation", "Playtest input repair"])
        result = json.loads(draft["test"])
        self.assertEqual((result["before"]["jumps"], result["after"]["jumps"]), (0, 1))
        self.assertGreaterEqual(result["score"], 85)
        self.assertFalse(dest.exists())
        self.assertFalse(self.server.sessions)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real GPU test")
    def test_screen_art_requires_real_pixels_in_project_and_package(self):
        project = self.work / "screen"
        (project / "scenes").mkdir(parents=True)
        (project / "textures").mkdir()
        (project / "scripts").mkdir()
        (project / "genesis.project.json").write_text(json.dumps(dict(
            schema_version=1, name="screen", archetype="2d_arcade", asset_root=".",
            entry_scene="scenes/main.scene.json", script_language="lua")))
        Image.new("RGB", (160, 90), (70, 126, 166)).save(project / "textures/bg.png")
        Image.new("RGB", (32, 32), (233, 114, 66)).save(project / "textures/box.png")
        def sprite(name, size, x, y, z):
            return dict(name=name, components=dict(sprite=dict(texture=f"textures/{name}.png",
                        columns=1, rows=1, frame_count=1, size=size, screen_position=[x, y, 0],
                        z_index=z, screen_space=True, playing=False)))
        scene = dict(entities=[sprite("bg", 640, 0, 0, 0), sprite("box", 52, 180, 120, 1),
                               dict(name="game", components=dict(script=dict(path="scripts/main.lua")))])
        (project / "scenes/main.scene.json").write_text(json.dumps(scene))
        script = project / "scripts/main.lua"
        gameplay = """local n=0
__GENESIS_PLAYTEST__={snapshot=function() return {frame=n,phase='play'} end,
                      setSeed=function() end,reset=function() n=0 end}
function tick()
 n=n+1
 game_ui:begin()
 game_ui:panel(0,0,120,26,color(1,1,1,1),nil,0)
 %s
end
"""
        def play(required=None):
            return verify(self.server, project, self.work, os.environ["GENESIS_STUDIO_GPU"],
                          [dict(type="wait", frames=4)], self.progress.append, required=required)
        # A changing Lua state and visible top strip must not pass.
        script.write_text(gameplay % "game_ui:panel(0,42,640,318,color(0,0,0,1),nil,0)")
        with self.assertRaisesRegex(ValueError, "full-screen"):
            play()
        self.assertFalse((self.work / "game.gpkg").exists())
        script.write_text(gameplay % "")
        checks = play()["visual_checks"]
        self.assertEqual((checks["sprites_submitted"], checks["sprites_matched"]), (2, 2))
        self.assertEqual(checks["package_frame_delta"], 0)
        self.assertEqual(checks["frames_checked"], 2)
        # No ECS sprites: only a GameUI atlas cell, first visible and then occluded.
        scene["entities"] = scene["entities"][-1:]
        (project / "scenes/main.scene.json").write_text(json.dumps(scene))
        strip = Image.new("RGBA", (64, 32), "red")
        strip.paste("lime", (32, 0, 64, 32))
        strip.save(project / "textures/ui.png")
        ui = 'game_ui:spriteFrame("textures/ui.png",180,120,52,52,2,1)'
        required = {"sprite": {"textures/ui.png"}}
        script.write_text(gameplay % (ui + "\n if n>=9 then game_ui:panel(180,120,52,52,color(0,0,0,1),nil,0) end"))
        with self.assertRaisesRegex(ValueError, "No generated sprite"):
            play(required)
        script.write_text(gameplay % ui)
        checks = play(required)["visual_checks"]
        self.assertEqual((checks["sprites_submitted"], checks["sprites_matched"]), (1, 1))
        self.assertFalse(self.server.sessions)

    @unittest.skipUnless(os.environ.get("GENESIS_STUDIO_GPU"), "opt-in real GPU test")
    @patch.dict(os.environ, GENESIS_IMAGE_PROVIDER="", GENESIS_IMAGE_API_URL="")
    def test_player_and_packages(self):
        for name in studio_agent.TEMPLATES:
            with self.subTest(archetype=name):
                project = self.work / name
                init = self.server.call_tool("genesis_init_project", {"dir": str(project), "archetype": name})
                self.assertTrue(init["ok"], init)
                benchmark = name == "2d_top_down"
                result = verify(self.server, project, self.work, os.environ["GENESIS_STUDIO_GPU"],
                                [], self.progress.append, benchmark=benchmark)
                self.assertNotEqual(result["before"], result["after"])
                if name in ("2d_reflex", "2d_memory"):
                    self.assertEqual((result["after"]["hits"], result["after"]["score"]), (1, 10))
                self.assertEqual(result["score"] is not None, benchmark)
                self.assertFalse(self.server.sessions)
                self.assertGreater((self.work / "preview.png").stat().st_size, 100)
                entries = read_package(self.work / "game.gpkg")[1]
                for private in (".genesis_save", ".package_cache"):
                    self.assertFalse(list(self.work.rglob(private)))
                    self.assertFalse(any(private in path for path, *_ in entries))
        self.assertTrue(all(msg.isascii() and "\n" not in msg for msg in self.progress))


if __name__ == "__main__":
    unittest.main()
