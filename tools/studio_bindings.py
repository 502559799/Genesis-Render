"""Narrow corrections for generated Lua/scene bindings, never edits to a published game."""

import json
from pathlib import Path
import re

from genesis_cli import strip_lua_comments_and_strings
import studio_revision as rev


_HELD = re.compile(r"\binput\s*:\s*(mouseButtonDown|mouseDown)\s*\(\s*[012]\s*\)")
_RESTART = re.compile(
    r"""\blocal\s+(\w+)\s*=\s*\w+\s*:\s*get\s*\(\s*(['"])AudioStreamPlayer\2\s*\)"""
    r"\s+if\s+\1\s+then\s+(?P<reset>\1\.playing\s*=\s*false\s+"
    r"\1\.position\s*=\s*0(?:\.0+)?\s+\1\.playing\s*=\s*true)(?=\s+end\b)")
_BAD_INPUT = re.compile(
    r"\[UNKNOWN_API\] ([\w-]+\.lua):(\d+): 'input:(mouseButtonDown|mouseDown)' "
    r"does not exist on reflected type 'Input'")


def _methods(api, name):
    return {method.partition("(")[0] for method in api["types"].get(name, {}).get("methods", [])}


def _lua(text, api, fixes):
    code = strip_lua_comments_and_strings(text)
    edits = []
    inputs = _methods(api, "Input")
    # Only the reflected global, not a field, local, parameter or dynamic receiver.
    if (api["globals"].get("input") == "Input" and "button" in inputs
            and not re.search(r"\binput\b(?!\s*[:.])", code)):
        for m in _HELD.finditer(code):
            if m[1] in inputs or code[:m.start()].rstrip().endswith((".", ":")):
                continue
            edits.append((*m.span(1), "button"))
            fixes.add("held mouse button")
    # Match the complete typed restart idiom. A generic `.position = 0` could
    # refer to a user table, transform or another component and must not change.
    if "play" in _methods(api, "AudioStreamPlayer"):
        for m in _RESTART.finditer(text):
            if code.startswith("local", m.start()):
                edits.append((*m.span("reset"), m[1] + ":play(0)"))
                fixes.add("audio restart")
    for start, end, replacement in sorted(edits, reverse=True):
        text = text[:start] + replacement + text[end:]
    return text


def _scene(text, fixes):
    scene = json.loads(text)
    if not isinstance(scene, dict) or not isinstance(scene.get("entities"), list):
        raise ValueError("Scene must contain an entities array.")
    changed = False
    for entity in scene.get("entities", []):
        components = entity.get("components") if isinstance(entity, dict) else None
        if not isinstance(components, dict):
            continue
        key = "AudioStreamPlayer" if "AudioStreamPlayer" in components else "audio_player"
        player = components.get(key)
        if not isinstance(player, dict) or (key == "audio_player" and "stream_path" not in player):
            continue
        if ((key != "audio_player" and "audio_player" in components)
                or ("stream_path" in player and "stream" in player)):
            raise ValueError("Use only one components.audio_player with one stream path.")
        stream = player.get("stream_path", player.get("stream"))
        if not isinstance(stream, str) or not stream.startswith("audio/") or not rev.ASSET.fullmatch(stream):
            raise ValueError("Use components.audio_player.stream with a project-relative audio/name.wav.")
        del components[key]
        player.pop("stream_path", None)
        player["stream"] = stream
        components["audio_player"] = player
        changed = True
    if changed:
        fixes.add("scene audio bindings")
        return rev.dump(scene)
    return text


def correct(name, text, api, fixes):
    if name.endswith(".lua"):
        return _lua(text, api, fixes)
    if name.endswith(".scene.json") and ("AudioStreamPlayer" in text or "stream_path" in text):
        return _scene(text, fixes)
    return text


def interrupted_edits(draft, project):
    """Recover only a final implementation that already reached CLI validation."""
    task = draft.task
    if draft.input_repair or not draft.actions or task.get("phase") not in ("single", "hud"):
        return []
    error = _BAD_INPUT.search(task.get("diagnostic", ""))
    if not error:
        return []
    # Diagnostics intentionally contain no absolute paths. Never guess between
    # same-named modules, or change a file the model merely read.
    candidates = [name for name in set(draft.extra) if rev.editable(name) and Path(name).name == error[1]]
    if len(candidates) != 1:
        return []
    name = candidates[0]
    path = rev.local(project, name)
    if not path.is_file() or rev.digest(path) == draft.base.get(name):
        return []
    text = path.read_text(encoding="utf-8")
    code = strip_lua_comments_and_strings(text)
    if not any(m[1] == error[3] and code.count("\n", 0, m.start()) + 1 == int(error[2])
               for m in _HELD.finditer(code)):
        return []
    fixes = set()
    corrected = correct(name, text, task["api"], fixes)
    if "held mouse button" not in fixes:
        return []
    edits = [dict(path=name, content=corrected)]
    scene = rev.local(project, rev.SCENE)
    if rev.SCENE in draft.extra and rev.digest(scene) != draft.base.get(rev.SCENE):
        original = scene.read_text(encoding="utf-8")
        updated = correct(rev.SCENE, original, task["api"], fixes)
        if updated != original:
            edits.append(dict(path=rev.SCENE, content=updated))
    return edits
