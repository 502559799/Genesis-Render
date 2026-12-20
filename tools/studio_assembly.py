"""Local evidence for assets in one reviewed Studio generation. Never calls a provider."""

import hashlib
import mmap
from pathlib import Path
import struct
import wave
import zlib

if __package__:
    from . import genesis_pack, studio_models, studio_revision as rev
else:
    import genesis_pack
    import studio_models
    import studio_revision as rev


RULES = """
Use every newly generated sprite, background and WAV by literal relative path in the entry scene's
components or reachable Lua (audio:playFile or audio_player.stream for WAV). Only play SFX on events.
Concept PNGs are modeling references only; never display them. Keep each new GLB in the active main camera
at the end of the playtest and for 0.1 seconds after. Do not hide or replace the mesh from Lua.
Even on 2D edits, show all newly generated actors and targets and at least one new background (if planned)
in both captures. Use variant or effect only for nonpersistent sprites. A sheet must display one cell at a time.
"""


class VerificationError(ValueError):
    """An infrastructure failure cannot be fixed by editing the game's Lua or scene."""


def plan(local, external):
    # Keep only assembly intent. No provider job IDs, descriptions, quotes or model-supplied geometry.
    return [dict({k: v for k, v in item.items() if k != "prompt"}, provider=provider)
            for provider, items in (("local", local), ("external", external)) for item in items]


def restore(project, entries):
    """Treat saved metadata as project input. Measure the current files, not the old bounds."""
    if __package__:
        from .studio_checks import _asset_request, _check_asset_image, MAX_MEDIA_BYTES
    else:
        from studio_checks import _asset_request, _check_asset_image, MAX_MEDIA_BYTES

    if not isinstance(entries, list) or not 1 <= len(entries) <= 8:
        raise ValueError("Invalid asset assembly in .studio/chat.json")
    paths, specs = set(), []
    remaining = MAX_MEDIA_BYTES
    for entry in entries:
        if not isinstance(entry, dict) or entry.get("provider") not in ("local", "external") or "prompt" in entry:
            raise ValueError("Invalid assembly entry in .studio/chat.json")
        item = entry.copy()
        provider = item.pop("provider")
        if item.get("kind") in ("model", "concept"):
            item["prompt"] = "offline"
        if "image" in item and not isinstance(item["image"], str):
            raise ValueError("Invalid GLB concept link")
        path, tool, args = _asset_request(item, "external" if provider == "external" else "procedural",
                                          external_3d=provider == "external", auto_rig=True)
        file = rev.local(project, path)
        if path.lower() in paths or not file.is_file():
            raise ValueError(f"Missing or duplicate assembly asset: {path}")
        paths.add(path.lower())
        if item["kind"] == "model":
            specs.append(dict(entry, **studio_models.inspect_glb(file, include_geometry=True,
                                                                require_rig=item.get("rig", False))))
        else:
            remaining -= file.stat().st_size
            if remaining < 0:
                raise ValueError("Assembly images and audio exceed 8 MiB")
            if tool == "genesis_generate_image":
                _check_asset_image(file, args, concept=item["kind"] == "concept")
    return specs


def check_bindings(project, entries, specs, references):
    models = [item for item in entries if item["kind"] == "model"]
    concepts = {item["path"] for item in entries if item["kind"] == "concept"}
    if {m["image"] for m in models if "image" in m} != concepts:
        raise ValueError("Check the concept image link for each generated GLB.")
    paths = {m["path"] for m in models}
    measured = [s for s in specs if s["path"] in paths and s.get("geometry")]
    if {s["path"] for s in measured} != paths:
        raise ValueError("Missing measured GLB geometry for assembly.")
    studio_models.check_scene(project, measured)
    for item in entries:
        path, kind = item["path"], item["kind"]
        if kind == "model":
            continue
        if kind == "concept":
            if path in references:
                raise ValueError(f"{path} is a 3D concept only. Remove it from the scene and gameplay Lua.")
            continue
        if path not in references:
            raise ValueError(f"Unused generated {kind}: {path}. Use its literal path in an entry scene component "
                             "or reachable gameplay Lua.")
        if kind in ("bgm", "sfx"):
            try:
                with wave.open(str(rev.local(project, path)), "rb") as wav:
                    n = wav.getnframes()
                    size = n * wav.getnchannels() * wav.getsampwidth()
                    if not 0 < size <= 8 * 1024**2 or len(wav.readframes(n)) != size:
                        raise ValueError(f"Empty or truncated WAV: {path}")
            except (wave.Error, EOFError, struct.error):
                raise ValueError(f"Invalid generated WAV: {path}") from None


def check_package(project, package, entries):
    """Compare only planned assets, without extracting or copying the whole package."""
    expected = {item["path"] for item in entries}
    try:
        with package.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            _, table, base, length = genesis_pack.package_index(data, package)
            if base + length != len(data):
                raise ValueError("Unexpected package length")
            seen = {}
            for name, offset, stored, size, crc, mode in table:
                if name not in expected:
                    continue
                source = rev.local(project, name)
                if (name in seen or mode not in (0, 1) or offset + stored > length
                        or not 0 < stored <= size <= 64 * 1024**2 or size != source.stat().st_size):
                    raise ValueError(f"Invalid packaged asset: {name}")
                with memoryview(data)[base + offset:base + offset + stored] as chunk:
                    if mode:
                        decoder = zlib.decompressobj()
                        raw = decoder.decompress(chunk, size + 1)
                        if not decoder.eof or decoder.unused_data:
                            raise ValueError(f"Invalid compressed asset: {name}")
                    else:
                        raw = chunk
                    digest = hashlib.sha256(raw).hexdigest()
                    if len(raw) != size or zlib.crc32(raw) != crc or digest != rev.digest(source):
                        raise ValueError(f"Packaged asset differs from project: {name}")
                    seen[name] = digest
                    del raw
            missing = expected - seen.keys()
            if missing:
                raise ValueError("Missing packaged assets: " + ", ".join(sorted(missing)))
            return seen
    except (SystemExit, IndexError, struct.error, zlib.error, UnicodeError, OSError):
        raise VerificationError("Could not read the generated .gpkg asset table or payload.") from None
    except ValueError as exc:
        raise VerificationError(str(exc)) from None


def evidence(entries, frames, digests):
    # Both samples and their package replays must already agree.
    result = []
    for item in entries:
        path, kind = item["path"], item["kind"]
        if kind == "model":
            status = "main-view bounds (2/2); check occlusion and facing"
        elif kind == "concept":
            status = "reference only for " + ", ".join(m["path"] for m in entries if m.get("image") == path)
        elif kind in ("sfx", "bgm"):
            status = "WAV and reference; check playback"
        else:
            count = sum(Path(path).name in frame.matched for frame in frames)
            status = f"PNG pixel match ({count}/2)" if count else "reference only; check appearance"
        duplicate = next((r["path"] for r in result if digests[r["path"]] == digests[path]), None)
        if duplicate:
            status += f"; identical bytes to {duplicate}"
        result.append(dict(item, package_match=True, evidence=status))
    return result


def describe(rows):
    lines = ["Project and standalone package: identical asset bytes."]
    for row in rows:
        role = row.get("role", "actor") if row["kind"] == "sprite" else row["kind"]
        lines.append(f'{row["provider"]} / {role}: {row["path"]} - {row["evidence"]}')
    return "\n".join(lines)
