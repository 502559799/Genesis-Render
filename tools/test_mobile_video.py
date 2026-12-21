"""Mobile media package tests. Optional real Player replay with GENESIS_STUDIO_GPU."""
import io
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from mobile_assets import inspect_lua_package, prepare_package
from mobile_media_sample import make_sample, ROOT
import mobile_video as video


FFMPEG = shutil.which("ffprobe") and shutil.which("ffmpeg")
GPU = os.getenv("GENESIS_STUDIO_GPU")


class VideoTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)
        self.source = self.work / "input.gpkg"
        self.dest = self.work / "mobile.gpkg"

    def test_aliases_and_descriptors(self):
        def read(name):
            self.assertEqual(name, "media/clips/a.gvid.json")
            return b'{"source":"../movie.mov"}'
        for key in ("path", "video", "file", "source", "video_path"):
            self.assertEqual(video.video_source({key: "res://media/clips/a.gvid.json"}, "scene", read),
                             "media/movie.mov")
        self.assertIsNone(video.video_source({}, "scene", read))
        with self.assertRaisesRegex(ValueError, "missing video source"):
            video.video_source("asset.gvid.json", "scene", lambda _: b"{}")
        with self.assertRaisesRegex(ValueError, "unsupported"):
            video.video_source("archive.zip", "scene", read)

    def test_missing_tool_keeps_previous_output(self):
        make_sample(self.source, extras=False)
        self.dest.write_bytes(b"previous")
        with patch.object(video.shutil, "which", return_value=None), self.assertRaisesRegex(ValueError, "ffprobe"):
            prepare_package(self.source, self.dest)
        self.assertEqual(self.dest.read_bytes(), b"previous")

    def test_bad_cooked_index_fails(self):
        header = video.HEADER.pack(video.MAGIC, 1, 1, 30, 1, 1, 0)
        for raw in (video.MAGIC, header, header + struct.pack("<2Q", 48, 52) + b"junk",
                    header + struct.pack("<2Q", 48, 2**63) + b"junk"):
            with self.assertRaisesRegex(ValueError, "mobile video"):
                video.adapt_videos(["a.mp4"], lambda _: raw, {}, {}, [])

    @unittest.skipUnless(FFMPEG, "requires host FFmpeg")
    def test_round_trip_and_audio(self):
        make_sample(self.source, extras=False)
        original = self.source.read_bytes()
        path, title, app_id, changes = prepare_package(self.source, self.dest)
        self.assertEqual(path, self.dest)
        self.assertEqual(self.source.read_bytes(), original)
        self.assertEqual(len(changes), 1)
        meta, _, _, index, read = inspect_lua_package(path, "test", lambda *_: None)
        clip = read("media/sample.mp4")
        self.assertEqual(video.validate(clip), (320, 180, 90, 144000))
        self.assertTrue(any(clip[-144000 * 4:]))
        self.assertEqual({f["path"]: f["size"] for f in meta["files"]},
                         {name: len(read(name)) for name in index})
        with patch.object(video, "_encode", side_effect=AssertionError("double transcode")):
            self.assertEqual(prepare_package(path, self.work / "unused"), (path, title, app_id, []))
        with self.assertRaisesRegex(ValueError, "cannot overwrite"):
            prepare_package(self.source, self.source)
        self.assertEqual(self.source.read_bytes(), original)

    @unittest.skipUnless(FFMPEG, "requires host FFmpeg")
    def test_silent_fractional_rate_and_invalid_inputs(self):
        for rate in ("24000/1001", "61"):
            movie = subprocess.check_output(["ffmpeg", "-v", "error", "-nostdin", "-f", "lavfi", "-i",
                f"color=c=blue:s=1920x1080:r={rate}", "-frames:v", "6", "-c:v", "mpeg4", "-f", "matroska", "-"])
            updated = {}
            if rate == "61":
                with self.assertRaisesRegex(ValueError, "frame rate"):
                    video.adapt_videos(["clip.mkv"], lambda _: movie, {}, updated, [])
                continue
            video.adapt_videos(["clip.mkv"], lambda _: movie, {}, updated, [])
            clip = updated["clip.mkv"]
            self.assertEqual(video.validate(clip), (1280, 720, 6, 0))
            self.assertEqual(video.HEADER.unpack_from(clip)[3:5], (24000, 1001))
        with self.assertRaisesRegex(ValueError, "bad.mp4"):
            video.adapt_videos(["bad.mp4"], lambda _: b"not video", {}, {}, [])

    @unittest.skipUnless(GPU and FFMPEG, "set GENESIS_STUDIO_GPU to replay the cooked sample")
    def test_player(self):
        make_sample(self.source)
        prepare_package(self.source, self.dest)
        self.source.unlink()
        actions = [dict(type="wait", frames=30)]
        commands = [dict(op="open", backend=GPU, package=str(self.dest), asset_root=str(self.work),
                         width=640, height=360, headless=True, fixed_dt=1/60)]
        for control in (None, "mute", "play", "seek", "rate", "play", "mute"):
            steps = ([dict(type="click_button", id=control)] if control else []) + actions
            commands.extend([dict(op="act", actions=steps), dict(op="inspect")])
            if not control:
                commands.append(dict(op="capture", path=str(self.work / "frame.png")))
        commands.extend([dict(op="act", actions=[dict(type="click_button", id="tone")]),
                         dict(op="inspect"), dict(op="close")])
        run = subprocess.run([ROOT / "build/bin/genesis_player", "--playtest-ipc", "--backend", GPU],
            input="".join(json.dumps(dict(cmd, id=i)) + "\n" for i, cmd in enumerate(commands)),
            env=dict(os.environ, SDL_AUDIODRIVER="dummy"), text=True, capture_output=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertNotIn("[ERROR]", run.stderr)
        replies = [json.loads(line) for line in run.stdout.splitlines() if line.startswith("{")]
        self.assertEqual(len(replies), len(commands), run.stderr)
        for r in replies:
            self.assertTrue(r["ok"] and not r.get("script_errors") and not r.get("is_blank"), r)
        states = [r for cmd, r in zip(commands, replies) if cmd["op"] == "inspect"]
        self.assertFalse(any(r["snapshot"]["error"] for r in states), states)
        start, mute, paused, seek, fast, play, unmute, tone = [r["snapshot"] for r in states]
        self.assertTrue(start["audio"] and start["frames"] > 1 and start["width"] == 320, start)
        self.assertEqual([r["active_voices"] for r in states[:-1]], [1, 0, 0, 0, 0, 0, 1])
        self.assertTrue(tone["tone"])
        self.assertFalse(mute["sound"] or paused["playing"])
        self.assertEqual(seek["cursor"], 30)
        self.assertEqual(fast["cursor"], 30)
        self.assertTrue(play["playing"] and play["rate"] == 2 and play["pts"] > 1)
        self.assertTrue(unmute["sound"] and unmute["frames"] > start["frames"])
        from PIL import Image, ImageChops
        *_, read = inspect_lua_package(self.dest, "test", lambda *_: None)
        badges = [Image.open(io.BytesIO(read("textures/badge." + ext))).convert("RGBA") for ext in ("png", "webp")]
        self.assertEqual(badges[0].tobytes(), badges[1].tobytes())
        with Image.open(self.work / "frame.png") as img:
            left, right = img.crop((24, 136, 72, 184)), img.crop((568, 136, 616, 184))
            self.assertGreater(left.getpixel((12, 24))[1], 120)
            # Final compositing at different screen positions can round by one channel step.
            diff = ImageChops.difference(left, right).convert("RGB")
            self.assertLessEqual(max(high for _, high in diff.getextrema()), 1)


if __name__ == "__main__":
    unittest.main()
