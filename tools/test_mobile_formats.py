"""Offline tests; optional codecs run against generated samples in private temp dirs."""
import io
import math
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import wave
import zlib
from pathlib import Path
from unittest.mock import Mock, patch

if __package__:
    from . import mobile_formats as formats
else:
    import mobile_formats as formats

try:
    from PIL import Image, features
except ImportError:
    Image = None


def adapt(files):
    updated, changes = {}, []
    formats.adapt_formats(iter(files), files.__getitem__, updated, changes)
    return updated, changes


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))


def indexed_png(extra=b""):
    prefix = (formats._PNG + chunk(b"IHDR", struct.pack(">IIBBBBB", 64, 48, 8, 3, 0, 0, 0)) +
              chunk(b"gAMA", struct.pack(">I", 45455)) + chunk(b"PLTE", b"\x01\x02\x03\xec\xae\xff") +
              chunk(b"tRNS", b"\x00\x91") + extra)
    rows = (b"\x00" + b"\x00\x01" * 32) * 48
    packed = zlib.compress(rows, 0)
    return prefix + chunk(b"IDAT", packed[:20]) + chunk(b"IDAT", packed[20:]) + chunk(b"IEND", b"")


class MobileFormatsTest(unittest.TestCase):
    def test_native_files_and_non_media_are_not_opened(self):
        names = ["a.wav", "A.MP3", "b.jpg", "textures/c.JPEG", "media/video.mp4", "movie.ogv",
                 "model.glb", "embedded:foo.webp", "mesh:embedded:a.flac", "level.scene.json", "a.ogg.txt"]
        read = Mock(side_effect=AssertionError("unexpected read"))
        formats.adapt_formats(names, read, {}, [])
        read.assert_not_called()

    def test_lossless_png_without_pillow(self):
        original = indexed_png()
        with patch.dict(sys.modules, {"PIL": None}):
            updated, changes = adapt({"art/a.PNG": original})
        result = updated["art/a.PNG"]
        self.assertLess(len(result), len(original))
        self.assertIn(f"{len(original)} -> {len(result)} bytes", changes[0])
        self.assertEqual(original[:original.index(b"IDAT") - 4], result[:result.index(b"IDAT") - 4])
        self.assertEqual(zlib.decompress(result[result.index(b"IDAT") + 4:-16]), (b"\0" + b"\0\1" * 32) * 48)
        self.assertEqual(adapt(updated), ({}, []))
        if Image:
            with Image.open(io.BytesIO(original)) as src, Image.open(io.BytesIO(result)) as dst:
                self.assertEqual(src.info, dst.info)
                self.assertEqual(src.convert("RGBA").tobytes(), dst.convert("RGBA").tobytes())

    def test_png_skips_unsupported_chunks_corruption_and_expansion_limit(self):
        png = indexed_png()
        for data in (indexed_png(chunk(b"acTL", b"\0" * 8)), indexed_png(chunk(b"dSIG", b"x")),
                     png[:-1], png + b"trailer", png[:-2] + b"\0\0", b"not PNG"):
            self.assertEqual(adapt({"a.png": data}), ({}, []))
        with patch.object(formats, "_MAX_OUTPUT", 512):
            self.assertEqual(adapt({"a.png": png}), ({}, []))

    def test_dependencies_only_required_for_real_conversions(self):
        with patch.dict(sys.modules, {"PIL": None}), patch.object(shutil, "which", return_value=None):
            self.assertEqual(adapt({"a.webP": indexed_png(), "a.ogg": b"RIFF0000WAVE" + bytes(64),
                                    "b.flac": b"ID3" + bytes(7) + b"\xff\xfb\x90\x00"}), ({}, []))
            with self.assertRaisesRegex(ValueError, "a.webp.*Pillow"):
                adapt({"a.webp": b"RIFF0000WEBP"})
            with self.assertRaisesRegex(ValueError, "a.flac.*ffprobe"):
                adapt({"a.flac": b"fLaC"})

    def test_invalid_media_and_budget_failure_leave_caller_state_intact(self):
        updated, changes = {"a.scene.json": b"{}"}, ["scene"]
        with patch.object(subprocess, "run") as run:
            for name in ("s.mp3.ogg", "s.aac", "s.m4a", "s.flac", "s.webp"):
                files = {"a.png": indexed_png(), name: b"#EXTM3U\nhttps://example.invalid/test\n"}
                with self.assertRaisesRegex(ValueError, name):
                    formats.adapt_formats(files, files.__getitem__, updated, changes)
            with patch.object(formats, "_MAX_INPUT", 16), self.assertRaisesRegex(ValueError, "input limit"):
                adapt({"a.flac": b"fLaC" + bytes(16)})
            with patch.object(formats, "_MAX_TOTAL", 1), self.assertRaisesRegex(ValueError, "output limit"):
                adapt({"a.png": indexed_png()})
            run.assert_not_called()
        self.assertEqual((updated, changes), ({"a.scene.json": b"{}"}, ["scene"]))

    def test_offline_forced_container_timeout_and_missing_encoder(self):
        with patch.object(shutil, "which", return_value="ffprobe"), patch.object(
                subprocess, "run", side_effect=subprocess.TimeoutExpired("ffprobe", 30)) as run:
            with self.assertRaisesRegex(ValueError, "bad.m4a.*timed out"):
                adapt({"bad.m4a": b"0000ftypM4A "})
            args = run.call_args.args[0]
            self.assertEqual(args[args.index("-protocol_whitelist") + 1], "file")
            self.assertEqual(args[args.index("-f") + 1], "mov")
            self.assertEqual(args[args.index("-enable_drefs") + 1], "0")
            self.assertGreater(run.call_args.kwargs["timeout"], 0)
        probe = b'{"streams":[{"codec_type":"audio","channels":1}]}'
        with patch.object(shutil, "which", side_effect=["ffprobe", None]), patch.object(
                subprocess, "run", return_value=Mock(stdout=probe)):
            with self.assertRaisesRegex(ValueError, "missing ffmpeg"):
                adapt({"s.ogg": b"OggS\0"})

    @unittest.skipUnless(Image and features.check("webp"), "Pillow with WebP support required")
    def test_static_webp_rgba_and_rejected_animation(self):
        image = Image.new("RGBA", (16, 16), (100, 84, 12, 154))
        image.putpixel((0, 0), (57, 4, 8, 0))
        source = io.BytesIO()
        image.save(source, "WEBP", lossless=True, exact=True, icc_profile=b"profile")
        files = {"textures/角色.WEBP": source.getvalue()}
        updated, changes = adapt(files)
        self.assertIn("WebP -> PNG", changes[0])
        with Image.open(io.BytesIO(updated["textures/角色.WEBP"])) as result:
            self.assertEqual(result.format, "PNG")
            self.assertEqual(result.tobytes(), Image.open(io.BytesIO(source.getvalue())).tobytes())
            self.assertEqual(result.info["icc_profile"], b"profile")
        self.assertEqual(adapt(updated), ({}, []))
        with patch.object(formats, "_MAX_PIXELS", 10), self.assertRaisesRegex(ValueError, "pixel limit"):
            adapt(files)
        anim = io.BytesIO()
        image.save(anim, "WEBP", save_all=True, append_images=[Image.new("RGBA", image.size, "red")])
        with self.assertRaisesRegex(ValueError, "static"):
            adapt({"animated.webp": anim.getvalue()})

    @unittest.skipUnless(Image and features.check("webp"), "Pillow with WebP support required")
    def test_simple_webp_size_checked_before_decode(self):
        for lossless in (False, True):
            source = io.BytesIO()
            Image.new("RGB", (35, 19), "blue").save(source, "WEBP", lossless=lossless)
            files = {"simple.webp": source.getvalue()}
            with patch.object(formats, "_MAX_PIXELS", 664), patch.object(Image, "open") as decode:
                with self.assertRaisesRegex(ValueError, "pixel limit"):
                    adapt(files)
                decode.assert_not_called()
            updated, _ = adapt(files)
            self.assertEqual(Image.open(io.BytesIO(updated["simple.webp"])).size, (35, 19))


@unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "FFmpeg and ffprobe required")
class RealAudioTest(unittest.TestCase):
    def setUp(self):
        self.pcm = b"".join(struct.pack("<hh", i, -i)
                            for i in (int(16000 * math.sin(n / 9)) for n in range(9600)))

    def encode(self, suffix, *opts, sample_format="s16le"):
        with tempfile.TemporaryDirectory() as root:
            output = Path(root) / ("sample." + suffix)
            subprocess.run(["ffmpeg", "-v", "error", "-f", sample_format, "-ac", "2", "-ar", "48000",
                            "-i", "pipe:0", *opts, str(output)], input=self.pcm, check=True, timeout=30)
            return output.read_bytes()

    def test_real_audio_preserves_channels_rate_and_flac_samples(self):
        for suffix, codec in (("aac", "aac"), ("m4a", "aac"), ("ogg", "vorbis"), ("flac", "flac")):
            with self.subTest(suffix=suffix):
                raw = self.encode(suffix, "-c:a", codec, "-strict", "experimental")
                name = "音频/a." + suffix.upper()
                updated, changes = adapt({name: raw})
                self.assertIn(f"{len(raw)} -> {len(updated[name])} bytes", changes[0])
                with wave.open(io.BytesIO(updated[name])) as audio:
                    self.assertEqual((audio.getnchannels(), audio.getframerate(), audio.getsampwidth()),
                                     (2, 48000, 2))
                    decoded = audio.readframes(audio.getnframes())
                    self.assertGreater(len(decoded), len(self.pcm) * 0.8)
                    self.assertTrue(any(decoded))
                    if suffix == "flac":
                        self.assertEqual(decoded, self.pcm)
                with patch.object(formats, "_MAX_INPUT", 10), patch.object(shutil, "which", return_value=None):
                    self.assertEqual(adapt(updated), ({}, []))

    def test_24bit_flac_retains_low_bits(self):
        self.pcm = bytes(range(255)) * 200
        updated, _ = adapt({"24.flac": self.encode("flac", sample_format="s24le")})
        wav = updated["24.flac"]
        self.assertEqual(struct.unpack_from("<H", wav, 34)[0], 24)
        self.assertEqual(wav[wav.index(b"data") + 8:], self.pcm)

    def test_no_truncation_video_extraction_or_invalid_decode(self):
        raw = self.encode("flac")
        with patch.object(formats, "_MAX_OUTPUT", 1024), self.assertRaisesRegex(ValueError, "output limit"):
            adapt({"too_long.flac": raw})
        with self.assertRaisesRegex(ValueError, "bad.ogg"):
            adapt({"bad.ogg": b"OggS\x00not an audio stream"})
        movie = self.encode("mp4", "-f", "lavfi", "-i", "color=s=16x16:d=0.2", "-c:v", "mpeg4")
        self.assertEqual(adapt({"movie.mp4": movie}), ({}, []))
        with self.assertRaisesRegex(ValueError, "video"):
            adapt({"fake.m4a": movie})


if __name__ == "__main__":
    unittest.main()
