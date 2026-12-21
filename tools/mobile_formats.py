"""Offline adaptations for native mobile packages. Never extract package paths."""
import io
import json
import os
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path, PurePosixPath


_PNG = b"\x89PNG\r\n\x1a\n"
_AUDIO = {".aac", ".m4a", ".ogg", ".oga", ".opus", ".flac"}
_MAX_INPUT = 32 * 1024 * 1024
_MAX_OUTPUT = 64 * 1024 * 1024
_MAX_TOTAL = 256 * 1024 * 1024
_MAX_PIXELS = 4096 * 4096


def _compact_png(data):
    """Re-deflate the exact filtered scanlines; don't round-trip pixels or metadata."""
    if not data.startswith(_PNG) or not 256 <= len(data) <= _MAX_INPUT:
        return data
    pos, start, end = 8, None, None
    compressed = bytearray()
    for _ in range(8192):
        if pos + 12 > len(data):
            return data
        size, kind = struct.unpack_from(">I4s", data, pos)
        next_pos = pos + 12 + size
        if next_pos > len(data) or zlib.crc32(data[pos + 4:next_pos - 4]) != struct.unpack_from(
                ">I", data, next_pos - 4)[0]:
            return data
        if pos == 8:
            if kind != b"IHDR" or size != 13:
                return data
        elif kind == b"IDAT":
            if start is None:
                start = pos
            elif end != pos:
                return data
            end = next_pos
            compressed.extend(data[pos + 8:pos + 8 + size])
        elif kind == b"IEND":
            if size or next_pos != len(data) or not compressed:
                return data
            break
        elif kind not in (b"PLTE", b"tRNS", b"gAMA", b"sRGB", b"iCCP", b"cHRM", b"sBIT",
                          b"bKGD", b"pHYs", b"eXIf", b"tEXt", b"iTXt", b"zTXt", b"tIME"):
            return data  # Includes APNG, signed PNGs and unknown critical chunks.
        pos = next_pos
    else:
        return data

    try:
        decoder = zlib.decompressobj()
        rows = decoder.decompress(compressed, _MAX_OUTPUT + 1)
        if len(rows) > _MAX_OUTPUT or not decoder.eof or decoder.unused_data:
            return data
        packed = zlib.compress(rows, 9)
    except zlib.error:
        return data
    if len(packed) + 12 >= end - start:
        return data
    chunk = b"IDAT" + packed
    return (data[:start] + struct.pack(">I", len(packed)) + chunk +
            struct.pack(">I", zlib.crc32(chunk)) + data[end:])


def _webp(data):
    if not (data.startswith(b"RIFF") and data[8:12] == b"WEBP"):
        raise ValueError("expected a static WebP texture")
    try:
        from PIL import Image, features
    except ImportError as exc:
        raise ValueError("install Pillow with WebP support to convert textures") from exc
    if not features.check("webp"):
        raise ValueError("install Pillow with WebP support to convert textures")
    # libwebp can allocate the canvas during open(), before Pillow checks size.
    kind = data[12:16]
    if kind == b"VP8X" and len(data) >= 30:
        if data[20] & 2:
            raise ValueError("animated WebP is not a static texture")
        width = 1 + int.from_bytes(data[24:27], "little")
        height = 1 + int.from_bytes(data[27:30], "little")
    elif kind == b"VP8L" and len(data) >= 25:
        dims = struct.unpack_from("<I", data, 21)[0]
        width, height = (dims & 0x3fff) + 1, ((dims >> 14) & 0x3fff) + 1
    elif kind == b"VP8 " and len(data) >= 30:
        width, height = (v & 0x3fff for v in struct.unpack_from("<HH", data, 26))
    else:
        raise ValueError("invalid WebP header")
    if width * height > _MAX_PIXELS:
        raise ValueError("WebP texture exceeds the pixel limit")
    try:
        with Image.open(io.BytesIO(data), formats=["WEBP"]) as image:
            if image.is_animated or image.mode not in ("RGB", "RGBA"):
                raise ValueError("only static RGB/RGBA WebP textures are supported")
            if image.size != (width, height):
                raise ValueError("inconsistent WebP dimensions")
            output = io.BytesIO()
            image.save(output, "PNG", compress_level=9)
            return output.getvalue()
    except (OSError, SyntaxError, Image.DecompressionBombError) as exc:
        raise ValueError(f"cannot decode WebP: {exc}") from exc


def _audio_format(data):
    """Only pass recognized containers to fixed demuxers, never playlists or URLs."""
    if data.startswith(b"RIFF") and data[8:12] == b"WAVE":
        return None  # Also covers a previously prepared package.
    if data[4:8] == b"ftyp":
        return "mov"
    if data.startswith(b"OggS\x00"):
        return "ogg"
    offset = 0
    if data.startswith(b"ID3") and len(data) >= 10 and max(data[6:10]) < 128:
        offset = 10 + sum(v << shift for v, shift in zip(data[6:10], (21, 14, 7, 0)))
    if data.startswith(b"fLaC", offset):
        return "flac"
    if data.startswith(b"\xff", offset) and len(data) >= offset + 4:
        header = data[offset + 1]
        if header & 0xf6 == 0xf0:  # ADTS
            return "aac"
        if header & 0xe6 == 0xe2:  # MPEG audio layer III
            return None
    raise ValueError("expected AAC, M4A, Ogg/Opus or FLAC audio")


def _run(tool, args):
    # GUI-launched editors may not inherit the developer's Homebrew PATH.
    executable = shutil.which(tool, path=os.environ.get("PATH", os.defpath) + ":/opt/homebrew/bin:/usr/local/bin")
    if not executable:
        raise ValueError(f"install FFmpeg (missing {tool}) to convert audio")
    try:
        return subprocess.run(
            [executable, "-v", "error", *args], stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE if tool == "ffprobe" else subprocess.DEVNULL,
            stderr=subprocess.DEVNULL, check=True, timeout=30,
            env={k: v for k, v in os.environ.items() if k != "FFREPORT"},
        ).stdout
    except subprocess.TimeoutExpired as exc:
        raise ValueError(f"{tool} audio conversion timed out") from exc
    except (OSError, subprocess.CalledProcessError) as exc:
        raise ValueError(f"{tool} failed to read or convert audio; check input and codec support") from exc


def _wav(data, demuxer):
    with tempfile.TemporaryDirectory() as tmp:
        source, target = Path(tmp) / "input", Path(tmp) / "output.wav"
        source.write_bytes(data)  # Seekable input for M4A with a trailing moov atom.
        options = ["-max_alloc", str(_MAX_INPUT), "-max_streams", "8", "-threads", "1",
                   "-max_pixels", str(_MAX_PIXELS),
                   "-protocol_whitelist", "file", "-f", demuxer]
        if demuxer == "mov":
            options += ["-enable_drefs", "0", "-use_absolute_path", "0"]
        options += ["-i", str(source)]
        info = _run("ffprobe", [*options, "-of", "json", "-show_entries",
                                "stream=codec_type,channels,bits_per_raw_sample:stream_disposition=attached_pic"])
        streams = json.loads(info).get("streams", [])
        if any(s.get("codec_type") == "video" and not s.get("disposition", {}).get("attached_pic")
               for s in streams):
            raise ValueError("video streams cannot be converted as audio")
        audio = [s for s in streams if s.get("codec_type") == "audio"]
        if len(audio) != 1 or audio[0].get("channels") not in (1, 2):
            raise ValueError("expected one mono or stereo audio stream")
        # Preserve the sample rate, channel count and high-bit-depth FLAC/ALAC.
        bits = int(audio[0].get("bits_per_raw_sample", 16))
        codec = "pcm_s16le" if bits <= 16 else "pcm_s24le" if bits <= 24 else "pcm_s32le"
        _run("ffmpeg", ["-nostdin", "-xerror", "-abort_on", "empty_output", *options,
                        "-map", "0:a:0", "-vn", "-sn", "-dn",
                        "-map_metadata", "-1", "-map_chapters", "-1", "-bitexact", "-c:a", codec,
                        "-fs", str(_MAX_OUTPUT + 1), "-f", "wav", str(target)])
        # -fs can exit successfully after truncating. Never publish a partial clip.
        if target.stat().st_size > _MAX_OUTPUT:
            raise ValueError("decoded WAV exceeds the output limit")
        wav = target.read_bytes()
        if len(wav) <= 44 or not wav.startswith(b"RIFF") or wav[8:12] != b"WAVE":
            raise ValueError("ffmpeg produced an empty or invalid WAV")
        return wav


def adapt_formats(index, read, updated, changes) -> None:
    """Stage original-path replacements. ResourceIO/stb and AudioStream sniff magic."""
    staged, notes = {}, []
    total = 0
    for name in index:
        suffix = PurePosixPath(name).suffix.lower()
        if (suffix not in _AUDIO and suffix not in (".png", ".webp")) or ":" in name or name in updated:
            continue
        data = read(name)
        try:
            if suffix == ".png":
                result = _compact_png(data)
                if result is data:
                    continue
                action = "lossless PNG compression"
            elif suffix == ".webp":
                if data.startswith((_PNG, b"\xff\xd8\xff")):
                    continue
                if len(data) > _MAX_INPUT:
                    raise ValueError("WebP exceeds the input limit")
                result, action = _webp(data), "WebP -> PNG"
            else:
                demuxer = _audio_format(data)
                if not demuxer:
                    continue
                if len(data) > _MAX_INPUT:
                    raise ValueError("audio exceeds the input limit")
                result, action = _wav(data, demuxer), f"{suffix[1:].upper()} -> PCM WAV"
            total += len(result)
            if len(result) > _MAX_OUTPUT or total > _MAX_TOTAL:
                raise ValueError("adapted media exceeds the output limit")
        except (ValueError, OSError) as exc:
            raise ValueError(f"{name}: {exc}") from exc
        staged[name] = result
        notes.append(f"{name}: {action} ({len(data)} -> {len(result)} bytes)")
    updated.update(staged)
    changes.extend(notes)
