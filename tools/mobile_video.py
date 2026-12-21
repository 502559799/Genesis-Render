"""Offline cooking for short, seekable Video components. No FFmpeg on device."""
from fractions import Fraction
import json
import math
import os
from pathlib import Path
import posixpath
import shutil
import struct
import subprocess
import tempfile


MAGIC = b"GVID0001"
HEADER = struct.Struct("<8sIIIIII")
MAX_BYTES = 128 << 20
MAX_FRAME = 8 << 20
MAX_SECONDS = 120
MAX_FRAMES = 7200
MAX_DIM = 1280
RATE = 48000
# Force a local media demuxer instead of accepting playlists or URL inputs.
DEMUX = {".mp4": "mov", ".mov": "mov", ".m4v": "mov", ".mkv": "matroska",
         ".webm": "matroska", ".avi": "avi", ".h264": "h264", ".mpg": "mpeg",
         ".mpeg": "mpeg", ".ogv": "ogg", ".flv": "flv", ".gif": "gif"}


def video_source(item, where, read):
    """Mirror scene_loader and the descriptor-relative path in media_playback."""
    path = item if isinstance(item, str) else next(
        (item[k] for k in ("path", "video", "video_path", "source", "file")
         if isinstance(item.get(k), str)), "")
    if not path:
        return None  # empty components can get a source from Lua
    name = posixpath.normpath(path.removeprefix("res://"))
    if name.endswith(".gvid.json"):
        try:
            descriptor = json.loads(read(name))
        except (KeyError, ValueError) as exc:
            raise ValueError(f"{where}: missing or invalid video descriptor {name}") from exc
        ref = descriptor.get("source") if isinstance(descriptor, dict) else None
        if not isinstance(ref, str) or not ref:
            raise ValueError(f"{where}: missing video source in {name}")
        name = posixpath.normpath(ref[6:] if ref.startswith("res://") else
                                 posixpath.join(posixpath.dirname(name), ref))
    if Path(name).suffix.lower() not in DEMUX:
        raise ValueError(f"{where}: unsupported mobile video source {name}")
    return name


def validate(data):
    """Accept recooked packages only when the entire index and PCM extent fit."""
    if not HEADER.size <= len(data) <= MAX_BYTES:
        raise ValueError("invalid mobile video size")
    magic, w, h, num, den, count, pcm = HEADER.unpack_from(data)
    first = HEADER.size + (count + 1) * 8
    if (magic != MAGIC or not 0 < w <= MAX_DIM or not 0 < h <= MAX_DIM or
            not den or not 0 < num <= 60 * den or not 0 < count <= MAX_FRAMES or
            count * den > MAX_SECONDS * num or pcm > RATE * MAX_SECONDS or first >= len(data)):
        raise ValueError("invalid mobile video header")
    offsets = struct.unpack_from(f"<{count + 1}Q", data, HEADER.size)
    if offsets[0] != first or offsets[-1] + pcm * 4 != len(data):
        raise ValueError("invalid mobile video extent")
    for a, b in zip(offsets, offsets[1:]):
        if (not 4 < b - a <= MAX_FRAME or b > len(data) or
                data[a:a + 2] != b"\xff\xd8" or data[b - 2:b] != b"\xff\xd9"):
            raise ValueError("invalid mobile video frame index")
    return w, h, count, pcm


def _run(tool, args, timeout):
    # Finder-launched Editor usually has no Homebrew paths.
    binary = shutil.which(tool, path=os.environ.get("PATH", os.defpath) + ":/opt/homebrew/bin:/usr/local/bin")
    if not binary:
        raise ValueError(f"install FFmpeg ({tool}) on the export host to prepare video")
    try:
        result = subprocess.run([binary, "-v", "error", *args], stdin=subprocess.DEVNULL,
                                capture_output=True, timeout=timeout,
                                env={k: v for k, v in os.environ.items() if k != "FFREPORT"})
    except subprocess.TimeoutExpired as exc:
        raise ValueError(f"{tool} timed out preparing mobile video") from exc
    if result.returncode:
        raise ValueError(f"{tool} failed: {result.stderr.decode(errors='replace')[:500]}")
    return result.stdout


def _encode(folder, source, demux):
    path = folder / "input"
    path.write_bytes(source)
    options = ["-protocol_whitelist", "file", "-f", demux, "-max_pixels", "33554432", "-max_streams", "32"]
    if demux == "mov":
        options += ["-enable_drefs", "0", "-use_absolute_path", "0"]
    probe = json.loads(_run("ffprobe", [*options, "-show_entries",
        "stream=index,codec_type,width,height,avg_frame_rate,r_frame_rate,duration,start_time:"
        "stream_disposition=attached_pic:format=duration",
        "-of", "json", path], 20))
    streams = probe.get("streams", [])
    video = next((s for s in streams if s["codec_type"] == "video" and
                  not s.get("disposition", {}).get("attached_pic")), None)
    audio = next((s for s in streams if s["codec_type"] == "audio"), None)
    if not video or not video.get("width") or not video.get("height"):
        raise ValueError("no decodable video stream")
    duration = float(video.get("duration", probe.get("format", {}).get("duration", 0)))
    if not 0 <= duration <= MAX_SECONDS:
        raise ValueError("mobile clips must be at most 120 seconds")
    rate = video.get("avg_frame_rate")
    try:
        fps = Fraction(video["r_frame_rate"] if rate in (None, "0/0") else rate).limit_denominator(100000)
    except (KeyError, ZeroDivisionError, ValueError) as exc:
        raise ValueError("unknown frame rate; export a constant frame rate clip") from exc
    if not 0 < fps <= 60:
        raise ValueError("mobile clips require a frame rate in (0, 60]")
    w, h = video["width"], video["height"]
    scale = min(1., MAX_DIM / max(w, h))
    w, h = max(1, round(w * scale)), max(1, round(h * scale))
    frames, sound = folder / "frames.mjpg", folder / "audio.pcm"
    # Fixed rate matches Video.frame_id. The encoder writes concatenated JPEGs
    # without copied metadata; 0xff is byte-stuffed inside the entropy data.
    args = ["-nostdin", "-xerror", *options, "-noautorotate", "-threads", "2", "-i", path,
            "-map", f"0:{video['index']}", "-map_metadata", "-1", "-an",
            "-vf", f"setpts=PTS-STARTPTS,fps={fps},scale={w}:{h}", "-c:v", "mjpeg",
            "-pix_fmt", "yuvj420p", "-q:v", "4", "-threads", "2", "-f", "mjpeg",
            "-frames:v", str(MAX_FRAMES + 1), "-t", str(MAX_SECONDS + 1), "-fs", str(MAX_BYTES), frames]
    if audio:
        delay = float(audio.get("start_time", 0)) - float(video.get("start_time", 0))
        if not math.isfinite(delay) or abs(delay) > MAX_SECONDS:
            raise ValueError("invalid audio start time")
        args += ["-map", f"0:{audio['index']}", "-vn", "-af",
                 f"asetpts=PTS-STARTPTS+({delay})/TB,aresample={RATE}:async=1:first_pts=0",
                 "-ac", "2", "-ar", str(RATE), "-f", "s16le", "-t", str(MAX_SECONDS), sound]
    _run("ffmpeg", args, 180)
    if frames.stat().st_size >= MAX_BYTES:
        raise ValueError("mobile video exceeds 128 MiB; shorten or downscale it")
    jpeg = frames.read_bytes()
    ends = [0]
    while ends[-1] < len(jpeg):
        marker = jpeg.find(b"\xff\xd9", ends[-1])
        if marker < 0 or len(ends) > MAX_FRAMES:
            raise ValueError("incomplete or oversized mobile video")
        ends.append(marker + 2)
    count = len(ends) - 1
    if not count or count / fps > MAX_SECONDS:
        raise ValueError("expected a nonempty mobile clip of at most 120 seconds")
    if duration and abs(float(count / fps) - duration) > max(.1, 1.5 / float(fps)):
        raise ValueError("encoded duration differs from the source; check frame timing or clip size")
    pcm = sound.read_bytes() if audio else b""
    if audio and (not pcm or len(pcm) % 4):
        raise ValueError("cannot decode the video audio track")
    pcm = pcm[:round(count * RATE / fps) * 4]
    first = HEADER.size + len(ends) * 8
    if first + len(jpeg) + len(pcm) > MAX_BYTES:
        raise ValueError("mobile video exceeds 128 MiB; shorten or downscale it")
    return b"".join((HEADER.pack(MAGIC, w, h, fps.numerator, fps.denominator, count, len(pcm) // 4),
                     struct.pack(f"<{len(ends)}Q", *(first + end for end in ends)), jpeg, pcm))


def adapt_videos(index, read, references, updated, changes):
    for name, where in references.items():
        if name not in index:
            raise ValueError(f"{where}: missing packaged video {name}")
    total = 0
    for name in index:
        suffix = Path(name).suffix.lower()
        # Also cook videos assigned dynamically by Lua. GIF can instead be a texture.
        if suffix not in DEMUX or (suffix == ".gif" and name not in references):
            continue
        try:
            data = read(name)
            cooked = data
            if not data.startswith(MAGIC):
                with tempfile.TemporaryDirectory(prefix="genesis-video-") as folder:
                    cooked = _encode(Path(folder), data, DEMUX[suffix])
            w, h, count, pcm = validate(cooked)
            total += len(cooked)
            if total > 256 << 20:
                raise ValueError("combined mobile video exceeds 256 MiB")
            if cooked is not data:
                updated[name] = cooked
                changes.append(f"{name}: GVID {w}x{h}, {count} frames, "
                               f"{'48 kHz stereo' if pcm else 'silent'}, {len(data)} -> {len(cooked)} bytes")
        except (ValueError, OSError) as exc:
            raise ValueError(f"{name}: {exc}") from exc
