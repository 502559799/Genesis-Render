"""Studio playtests, asset plan validation and project/package acceptance checks."""

import json
import math
import os
import re
import shutil
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

if __package__:
    from . import game_catalog, studio_assembly, studio_ui, studio_vision
    from .genesis_cli import collect_scene_asset_refs
    from .studio_brief import evaluate
    from .studio_screen import check_screen, screen_textures
else:
    import game_catalog
    import studio_assembly
    import studio_ui
    import studio_vision
    from genesis_cli import collect_scene_asset_refs
    from studio_brief import evaluate
    from studio_screen import check_screen, screen_textures


_WIDTH, _HEIGHT = 640, 360
_FIELDS = {
    "press": {"type", "key", "frames"},
    "wait": {"type", "frames"},
    "click_button": {"type", "id"},
    "click": {"type", "x", "y", "button", "frames"},
    "drag": {"type", "x", "y", "to_x", "to_y", "button", "frames"},
    "vision_face": {"type", "tracked", "x", "y", "pucker", "frames"},
}
_KEY = re.compile(r"[a-z0-9]|(?:arrow)?(?:left|right|up|down)|space|enter|return|esc|escape|tab|backspace|shift|ctrl|alt")
PLAYTEST_RULES = f"""The headless playtest viewport is {_WIDTH}x{_HEIGHT} pixels, origin top left.
Use only press(key,frames), wait(frames), click_button(id), click(x,y), or drag(x,y,to_x,to_y,frames).
For dragging, test a held stroke across the target over 2..180 frames, e.g.
{{"type":"drag","x":220,"y":180,"to_x":420,"to_y":180,"frames":6}}. For menus use actual scene ui_widget.id
values (or the original game_ui button IDs in legacy games).
For both endpoints use integer x in 0..{_WIDTH-1}, y in 0..{_HEIGHT-1},
e.g. {{"type":"click","x":{_WIDTH//2},"y":{_HEIGHT//2}}}. No normalized coordinates or editor/window positions.
Use at most 24 actions, 1..180 frames each and 360 frames total including one release frame per non-wait input."""
_PRESETS = ("jump", "coin", "laser", "hit", "explosion", "powerup", "victory", "gameover", "heal", "click", "card", "shield")
MAX_MEDIA_BYTES = 8 * 1024 * 1024
_MAX_ASSETS = 8
_MAX_EXTERNAL_IMAGES = 4
_MAX_MODELS = 3
ASSET_RULES = f"""Optional game assets: return [] or up to {_MAX_ASSETS} objects. Only these formats are available:
sprite/background: textures/name.png, optional visual prompt (max 240 characters). Describe an original subject,
palette and setting, not services, URLs or commands. Backgrounds are opaque 640x360. Sprites have 1..8 frames
(optional frames field), each 64x64 with transparent margins, in a single horizontal row.
Give each sprite a role: actor (default), target, effect (transient only) or variant (alternate pose or later level).
For new 2D gameplay every actor and target must be visible together at the end of the test, plus a background if planned.
Use separate assets for player poses, other actors, distinct environments and effects (e.g. a spark burst sprite).
Choose only assets the game actually uses. For multiple levels vary layout, mechanics and scenery, not just tint.
sfx: audio/name.wav, preset must be one of {', '.join(_PRESETS)}.
bgm: audio/name.wav, no preset. Use only kind and path plus the optional fields above.
Use new, unique names: 1..48 ASCII letters/digits, underscores or hyphens, starting with a letter or digit.
No subfolders, spaces, URLs or absolute paths. Never overwrite existing assets."""


def asset_rules(provider, *, external_3d=False, auto_rig=False):
    rules = ASSET_RULES
    if provider == "external":
        rules += f"\nAt most {_MAX_EXTERNAL_IMAGES} images including backgrounds, sprites and any concepts."
    if not external_3d:
        return rules + "\nNo new GLB files. Reuse suitable project resources or engine primitives."
    rules += f"""
For 3D games use up to {_MAX_MODELS} original GLB assets, one per distinct actor or prop. Reuse an existing
project model if suitable. For a new 3D game include the main subject. Example:
{{"kind":"model","path":"models/courier.glb","parts":["courier"],"prompt":"Original humanoid courier, clean silhouette, relaxed A pose"}}.
All models need a short visual prompt (max 240 printable characters). No commands, links or local file references.
With two or more models, "parts" is REQUIRED on every model (optional for a single model). List all physical
parts it owns: 1..8 distinct lowercase snake_case IDs, 1..32 ASCII characters each, starting with a letter.
Use one ID and ONE owner per physical part across the entire plan. Exclude other models' parts and separate
moving actors from both model and concept prompts. Never request a complete assembly plus its components.
Use distinct descriptions and concepts. Generate repeated props once and instance the GLB at different poses.
Plan a visible, uniquely named entity per model. Optional "face_camera":true is for static props with a low/open
side facing the player, never rigged actors. For an interaction point inside the model, set "anchor":"TargetPivot":
a unique translation-only root pivot, not the mesh name (1..48 ASCII letters/digits/underscores, no leading digit).
Prefer primitives for precise collision surfaces. Do not invent prices or flags."""
    if auto_rig:
        rules += '\nSet "rig":true on humanoid actors only; use a full body A pose, separated limbs, no props.'
    else:
        rules += '\nRigging is disabled. Do not request rigging or promise skeletal animation.'
    if provider == "external":
        rules += """
Prefer a front-view concept image for each distinct 3D character. Add a separate item:
{"kind":"concept","path":"textures/courier.png","prompt":"Full body original courier, front view, plain backdrop"}.
Then add "image":"textures/courier.png" to that model. Only concepts in this batch may be sent to the 3D provider.
For rigged actors this reference is required: describe all appearance details and the A pose in the concept
prompt, as the 3D service may see just the image. Use text-only models for props. Do not use sprite strips,
existing user files or URLs as concept images."""
    return rules


class AssetPlanError(ValueError):
    """Invalid model input, detected before any material is generated."""


def _detail(error) -> str:
    """Keep the first actionable diagnostic and Lua line number, not local paths/logs."""
    if isinstance(error, list):
        error = error[0] if error else ""
    lines = str(error).strip().splitlines()
    text = next((line for line in lines if line.lstrip().startswith("- ")), lines[0] if lines else "")
    text = re.sub(r"(?<![\w.])(?:\.\.\.[^/\s]*|[A-Za-z]:)?[/\\](?:[^:'\"/\\]*[/\\])*", "", text)
    text = re.sub(r"(?i)(?:bearer|api[_-]?key|password|secret|token)\b.*|sk-[\w-]+", "[redacted]", text)
    return " ".join(text.split())[:240] or "no diagnostic returned"


def _call(server, name, **kwargs):
    try:
        result = server.call_tool(name, kwargs)
    except Exception as exc:
        raise ValueError(f"{name}: {_detail(exc)}") from None
    if not isinstance(result, dict):
        raise ValueError(f"{name}: invalid MCP response")
    if result.get("ok") is not True:
        reason = result.get("errors") or result.get("error") or result.get("output") or ""
        raise ValueError(f"{name}: {_detail(reason)}")
    return result


def _integer(value, low, high, field):
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"{field} must be an integer in {low}..{high}")
    return value


def _default_actions(archetype):
    if archetype not in game_catalog.TEMPLATES:
        raise ValueError("Provide playtest actions for this archetype")
    return game_catalog.TEMPLATES[archetype]["actions"]


def _pixel(value, size, field):
    # Accept only lossless alternate spellings of an integer pixel. In particular,
    # never infer another viewport, clip invalid coordinates or round a fraction.
    if isinstance(value, str) and re.fullmatch(r"[0-9]{1,6}(?:\.0{1,6})?", value):
        value = int(value.split(".")[0])
    if type(value) is float and value.is_integer() and 0 <= value < size:
        value = int(value)
    if type(value) is not int or not 0 <= value < size:
        got = str(value)[:24] if type(value) in (float, int) else type(value).__name__
        raise ValueError(f"{field} must be an integer in 0..{size - 1} (got {got})")
    return value


def playtest_actions(actions, archetype, *, vision=()):
    if not isinstance(actions, list) or len(actions) > 24:
        raise ValueError("actions must be an array of at most 24 inputs")
    total = 0
    checked = []
    for index, action in enumerate(actions or _default_actions(archetype), 1):
        kind = action.get("type") if isinstance(action, dict) else None
        if not isinstance(kind, str) or kind not in _FIELDS or action.keys() - _FIELDS[kind]:
            raise ValueError("Only press, wait, click_button, click and drag inputs are allowed")
        action = dict(action)
        if kind == "vision_face":
            if "FaceTracker" not in vision or type(action.get("tracked")) is not bool:
                raise ValueError("vision_face requires FaceTracker and a boolean tracked flag.")
            for key in ("x", "y", "pucker"):
                value = action.get(key)
                if action["tracked"]:
                    if type(value) not in (int, float) or not 0 <= value <= 1:
                        raise ValueError(f"vision_face.{key} must be a number in 0..1.")
                elif key in action:
                    raise ValueError("Use only tracked:false and frames for a lost face.")
            action.setdefault("frames", 1)
        elif kind == "press":
            key = action.get("key")
            if not isinstance(key, str) or not key.isascii() or not _KEY.fullmatch(key.lower()):
                raise ValueError("Invalid press key")
        elif kind == "click_button":
            ident = action.get("id")
            if not isinstance(ident, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,48}", ident):
                raise ValueError("Invalid click_button id")
        elif kind in ("click", "drag"):
            for prefix in ("", "to_") if kind == "drag" else ("",):
                for axis, size in (("x", _WIDTH), ("y", _HEIGHT)):
                    field = prefix + axis
                    action[field] = _pixel(action.get(field), size, f"Playtest input {index}: {kind}.{field}")
            _integer(action.get("button", 0), 0, 2, f"{kind}.button")
        frames = action.get("frames", {"press": 2, "click": 1, "click_button": 1, "drag": 6}.get(kind))
        total += _integer(frames, 2 if kind == "drag" else 1, 180, "frames")
        total += int(kind not in ("wait", "vision_face"))  # release tick
        checked.append(action)
    if total > 360:
        raise ValueError("Playtest inputs exceed 360 frames including key/button releases")
    return checked


def _check_runtime(result):
    vision = result.get("vision")
    if isinstance(vision, dict) and (vision.get("live") or vision.get("status") == "live"):
        raise RuntimeError("Unexpected live camera in a headless playtest. Stopping without publishing frames.")
    error = result.get("script_errors") or result.get("snapshot_error") or result.get("last_scene_error")
    if error:
        raise ValueError(f"Player: {_detail(error)}")


def _snapshot(result):
    _check_runtime(result)
    state = result.get("snapshot")
    if not isinstance(state, dict) or not state:
        raise ValueError("__GENESIS_PLAYTEST__.snapshot() must return a nonempty Lua state table")
    return state


def _summary(state):
    # Never return arbitrary strings, file contents or nested objects from a script.
    fields = ("score", "best", "points", "wins", "turn", "player_hp", "enemy_hp", "player_shield",
              "px", "py", "x", "y", "height", "jumps", "on_ground", "waves", "hazards", "seed",
              "hp", "lives", "level", "coins", "count", "frame", "time", "started", "game_over",
              "shots", "hits", "angle", "yaw", "power")
    result = {k: state[k] for k in fields if type(state.get(k)) in (int, bool, float) and math.isfinite(state[k])}
    if state.get("phase") in ("title", "menu", "play", "playing", "paused", "over", "victory", "defeat", "win", "lose"):
        result["phase"] = state["phase"]
    return result


def _visual_checks(*samples):
    """Use Player diagnostics only; never forward widget labels or local paths."""
    totals = dict(font_checked=False, missing_glyphs=0, sheet_fallback=False, contrast_fallback=False)
    for sample in samples:
        widgets = [w for w in sample.get("ui_widgets", []) if isinstance(w, dict)]
        if sample.get("font_ready") is False and any(
                w.get("kind") in ("button", "label") and w.get("label") for w in widgets):
            raise ValueError("GameUI has text but no font loaded. Check the Player font configuration.")
        if sample.get("font_ready") is True and "missing_glyphs" in sample:
            totals["font_checked"] = True
        if sample.get("missing_glyphs", 0):
            raise ValueError("Player detected missing glyphs. Use supported characters or configure "
                             "GENESIS_FONT_FALLBACK before starting Editor.")
        for key in ("sheet_fallback", "contrast_fallback"):
            totals[key] |= any(w.get(key) is True for w in widgets)
    return totals


@dataclass
class _Frame:
    image: Image.Image
    state: dict
    stats: dict
    matched: set
    model_rects: dict


@dataclass
class ReviewSamples:
    """Private, opt-in comparison data. Never serialize raw snapshots or images to the Editor."""
    frames: list = field(default_factory=list)
    digests: dict = field(default_factory=dict)
    states: list = field(default_factory=list)


def _play(server, backend, actions, capture, *, textures=None, required=None, models=(), sheets=None, scene_ui=None, **target):
    opened = _call(server, "genesis_playtest_open", **target, backend=backend, headless=True,
                   width=_WIDTH, height=_HEIGHT, fixed_dt=1 / 60, seed=42)
    sid = opened.get("session_id")
    if not sid:
        raise ValueError("Player did not return a session_id")
    try:
        before = _snapshot(opened)
        acted = _call(server, "genesis_playtest_act", session_id=sid, actions=actions)
        _check_runtime(acted)
        inspected = _call(server, "genesis_playtest_inspect", session_id=sid)
        after = _snapshot(inspected)
        if any(a["type"] == "vision_face" for a in actions):
            vision = inspected.get("vision")
            if not isinstance(vision, dict) or vision.get("status") != "replay" or vision.get("live") is not False:
                raise ValueError("Player did not confirm synthetic Vision replay. Check FaceTracker and Player support.")
        if before == after:
            raise ValueError("Lua snapshot unchanged after input; check controls and snapshot fields")
        frames, diagnostics = [], [opened, acted, inspected]
        # The first capture is the cover. captureFrame itself ticks Lua without
        # incrementing frameCount; five normal steps + capture sample ~100 ms later.
        target_frame = None
        for path in (capture, capture.with_suffix(".follow.png")):
            advance = {} if target_frame is None else {"frame": target_frame}
            if models:
                advance["model_assets"] = models
            frame = _call(server, "genesis_playtest_capture", session_id=sid, path=str(path), **advance)
            _check_runtime(frame)
            if models:
                if not isinstance(frame.get("models_in_view"), list):
                    raise studio_assembly.VerificationError("Rebuild GenesisPlayer for GLB main-view checks.")
                missing = [name for name in models if name not in frame["models_in_view"]]
                if missing:
                    raise ValueError(f"GLB outside main view at capture {len(frames) + 1}: {', '.join(missing)}. "
                                     "Check camera, Lua visibility, motion, mesh scale and test actions.")
            final = _call(server, "genesis_playtest_inspect", session_id=sid)
            _check_runtime(final)
            if frame.get("is_blank") is not False or not path.is_file():
                raise ValueError("Player capture is missing or blank")
            if type(frame.get("frame")) is not int or frame["frame"] < 0:
                raise ValueError("Player did not report a capture frame number.")
            if target_frame is not None and frame["frame"] != target_frame:
                raise ValueError("Player did not reach the requested follow-up frame.")
            target_frame = frame["frame"] + 5
            diagnostics.append(final)
            state, matched = _snapshot(final), set()
            # Keep 640x360 RGB data for the comparison, not a second PNG decode.
            with Image.open(path, formats=["PNG"]) as png:
                image = png.convert("RGB")
            if not any(lo != hi for lo, hi in image.getextrema()):
                raise ValueError("Player capture is not a nonblank PNG")
            stats = check_screen(image, final, textures or {}, required, matched_assets=matched, sheets=sheets)
            frames.append(_Frame(image, state, stats, matched, frame.get("model_rects", {})))
        visual = _visual_checks(*diagnostics)
        if scene_ui:
            visual["scene_ui"] = studio_ui.check_runtime(scene_ui, diagnostics)
        visual.update(frames[0].stats, frames_checked=len(frames))
        return before, after, visual, frames
    finally:
        _call(server, "genesis_playtest_close", session_id=sid)


def _compare_frame(source, replay, index):
    if source.state != replay.state:
        raise ValueError(f"Gameplay state differs after capture {index}.")
    if source.matched != replay.matched:
        raise ValueError(f"Visible PNG assets differ at capture {index}. Check packaged textures.")
    if any(replay.stats.get(k, 0) < n for k, n in source.stats.items()):
        raise ValueError(f"Fewer screen sprites reached package capture {index}. Check packaged textures.")
    if source.image.size != replay.image.size:
        raise ValueError("Capture size differs from the source project.")
    diff = ImageChops.difference(source.image, replay.image)
    if not diff.getbbox():
        return 0.0
    delta = max(ImageStat.Stat(diff).mean)
    r, g, b = diff.split()
    maximum = ImageChops.lighter(r, ImageChops.lighter(g, b))
    changed = sum(maximum.histogram()[33:]) / (diff.width * diff.height)
    if delta > 12 or changed > .10:
        raise ValueError(f"Visual mismatch at capture {index}: max channel mean error {delta:.2f}/255, "
                         f"{changed:.1%} of pixels differ by >32. Check assets and deterministic effects.")
    return round(delta, 3)


def _check_relative(path):
    if not isinstance(path, str) or Path(path).is_absolute() or ".." in Path(path).parts or "\\" in path or ":" in path:
        raise ValueError("Use only project-relative scene and asset paths")


def _stage(project, dest):
    # Match the packer's exclusions, and never follow a link out of the source.
    shutil.copytree(project, dest, symlinks=True, ignore=shutil.ignore_patterns(".*", "*.gpkg", "__pycache__"))
    if any(p.is_symlink() for p in dest.rglob("*")):
        raise ValueError("Studio projects cannot contain symbolic links")
    manifest = json.loads((dest / "genesis.project.json").read_text(encoding="utf-8"))
    if not isinstance(manifest, dict) or manifest.get("script_language", "lua") != "lua":
        raise ValueError("Expected a Lua genesis.project.json manifest")
    _check_relative(manifest.get("asset_root", "."))
    _check_relative(manifest.get("entry_scene"))
    _check_relative(manifest.get("audio_bus_layout", ""))
    scenes = manifest.get("scenes", {})
    if not isinstance(scenes, dict):
        raise ValueError("manifest.scenes must be an object")
    for path in scenes.values():
        _check_relative(path)
    vision = set()
    for scene in (*dest.rglob("*.scene.json"), *dest.rglob("*.prefab.json")):
        data = json.loads(scene.read_text(encoding="utf-8"))
        # Include secondary scenes and projects without Studio chat metadata.
        vision.update(studio_vision.scene_types(data))
        for _, path in collect_scene_asset_refs(data):
            _check_relative(path)
    return manifest.get("archetype"), sorted(vision)


def _case(archetype, vision, *, actions, required, brief, assembly, scene_ui=None):
    if vision:
        if actions == []:
            actions = [{"type": "wait", "frames": 30}]
        brief = studio_vision.manual_brief(brief, [])
    return dict(inputs=playtest_actions(actions, archetype, vision=vision), required=required,
                brief=brief, assembly=assembly, scene_ui=scene_ui)


def _run_case(server, clean, root, backend, vision, report, *, inputs, required, brief, assembly, scene_ui, packed=None,
              samples=None):
    """Fresh save/cache roots for each input sequence. All cases use the same build."""
    report(f"Playtesting project on {backend}")
    art = dict(textures=screen_textures(clean, required), required=required, scene_ui=scene_ui,
               sheets={Path(a["path"]).name: a["frames"] for a in assembly if a.get("frames", 1) > 1},
               models={a["path"]: a.get("anchor", "") for a in assembly if a["kind"] == "model"})
    run, standalone = root / "run", root / "standalone"
    shutil.copytree(clean, run)
    before, after, visual, frames = _play(server, backend, inputs, root / "preview.png", project=str(run), **art)
    passed = evaluate(brief, before, after)
    standalone.mkdir()
    package = standalone / "game.gpkg"
    if packed is None:
        report("Packing game.gpkg")
        _call(server, "genesis_pack_gpkg", project=str(clean), output=str(package))
        if not package.is_file() or not package.stat().st_size:
            raise ValueError("Packager did not produce game.gpkg")
    else:
        shutil.copyfile(packed, package)
    if assembly:
        report("Checking generated asset bytes in the standalone package")
        digests = studio_assembly.check_package(clean, package, assembly)
    report("Replaying standalone package")
    try:
        start, end, diagnostics, replay = _play(server, backend, inputs, root / "replay.png", package=str(package),
                                                asset_root=str(standalone), **art)
        evaluate(brief, start, end)
        if (start, end) != (before, after):
            raise ValueError("Gameplay state differs from the source project for identical inputs.")
        if scene_ui and visual["scene_ui"] != diagnostics["scene_ui"]:
            raise ValueError("Visible scene UI differs from the source project.")
        pairs = zip(frames, replay, strict=True)
        visual["package_frame_delta"] = max(_compare_frame(a, b, i) for i, (a, b) in enumerate(pairs, 1))
        visual["font_checked"] &= diagnostics["font_checked"]
        for key in ("sheet_fallback", "contrast_fallback"):
            visual[key] |= diagnostics[key]
    except studio_assembly.VerificationError:
        raise
    except ValueError as exc:
        raise ValueError(f"Package replay: {exc}") from None
    if samples is not None and not vision:
        # Compare all replay states locally, but never review images from earlier turns.
        samples.states.append((before, after, *(f.state for f in frames)))
        if packed is None:
            samples.frames = frames
            samples.digests = digests if assembly else {}
    start, end = _summary(before), _summary(after)
    if start == end:
        end["other_state_changed"] = True
    result = {"before": start, "after": end, "visual_checks": visual}
    if vision:
        result["vision"] = dict(components=vision, headless=True, live_verified=False,
                                manual_review_required=True,
                                synthetic_face_replay=any(a["type"] == "vision_face" for a in inputs))
    if assembly:
        result["assembly"] = studio_assembly.evidence(assembly, frames, digests)
    if brief:
        result["snapshot_checks"] = passed
        result["manual_checks"] = [f"R{i}" for i, req in enumerate(brief["requirements"], 1)
                                   if req["check"] is None]
    return result


def verify(server, project: Path, work: Path, backend: str, actions: list, report, *, benchmark=False,
           required=None, brief=None, assembly=(), previous=(), samples=None, scene_ui=None) -> dict:
    """Check an isolated project, then replay its package and publish verified outputs."""
    if backend not in ("gl", "vulkan", "metal", "webgpu"):
        raise ValueError("Invalid playtest backend")
    try:
        if project.is_symlink() or work.is_symlink() or work.resolve().is_relative_to(project.resolve()):
            raise ValueError("Use a separate Studio work directory outside the project")
        work.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=work, prefix=".studio-check-") as temp:
            root = Path(temp).resolve()
            clean = root / "clean"
            report("Validating project")
            archetype, vision = _stage(project, clean)
            if vision:
                report("Vision: headless technical replay only. Live camera input requires manual review.")
            current = _case(archetype, vision, actions=actions, required=required, brief=brief, assembly=assembly,
                            scene_ui=scene_ui)
            prior_cases = [_case(archetype, vision, **case) for case in previous]
            validation = _call(server, "genesis_validate_project", target=str(clean))
            for warning in validation.get("warnings", []):
                if "[SCRIPT_ASSET_MISSING]" in warning:
                    raise ValueError(_detail(warning))

            result = _run_case(server, clean, root, backend, vision, report, samples=samples, **current)
            package = root / "standalone/game.gpkg"
            for offset, case in enumerate(prior_cases, 1):
                report(f"Rechecking previous turn -{offset} on project and package")
                try:
                    with tempfile.TemporaryDirectory(dir=root) as scratch:
                        prior = _run_case(server, clean, Path(scratch), backend, vision, report,
                                          packed=package, samples=samples, **case)
                    result.setdefault("previous", []).append(prior)
                except studio_assembly.VerificationError:
                    raise
                except ValueError as exc:
                    raise ValueError(f"Previous turn -{offset}: {exc} Restore that behavior without changing "
                                     "the earlier test inputs.") from None

            score = None
            if benchmark:
                report("Scoring four rendering backends")
                # Bench must use a project copy: for packages it uses the engine's default cache.
                bench = _call(server, "genesis_bench_evaluate", target=str(clean), all_backends=True, record_errors=False)
                score = _integer(bench.get("score"), 0, 100, "benchmark score")
                if score < 85 or bench.get("dimensions", {}).get("backend_parity", {}).get("passed") is not True:
                    raise ValueError(f"Bench: {score}/100. Need at least 85 and four-backend parity.")
            (root / "preview.png").replace(work / "preview.png")
            package.replace(work / "game.gpkg")
            result["score"] = score
            return result
    except (OSError, json.JSONDecodeError, UnicodeError, AttributeError, TypeError) as exc:
        raise ValueError(f"Project check: {_detail(exc)}") from None


def _asset_location(kind):
    if kind in ("sprite", "background", "concept"):
        return "textures", "png"
    if kind == "model":
        return "models", "glb"
    if kind in ("sfx", "bgm"):
        return "audio", "wav"
    raise AssetPlanError("Unknown asset kind. Use only the asset types enabled for this job.")


def normalize_asset_paths(assets, design):
    """Treat ordinary relative names as hints. Never open a path supplied as a hint."""
    if not isinstance(assets, list) or len(assets) > _MAX_ASSETS:
        raise AssetPlanError(f"assets must be an array of at most {_MAX_ASSETS} requests")
    normalized, aliases, concepts = [], {}, {}
    for index, item in enumerate(assets, 1):
        if not isinstance(item, dict):
            raise AssetPlanError(f"Asset {index} must be an object")
        kind, path = item.get("kind"), item.get("path")
        folder, ext = _asset_location(kind)
        hint = "" if path is None else path
        if not isinstance(hint, str) or len(hint) > 240:
            raise AssetPlanError(f"Asset {index}: expected a short relative path")
        hint = hint.removeprefix("res://").removeprefix("./")
        if hint and (any(part.startswith(".") or not part for part in hint.split("/"))
                     or any(c in hint for c in ":\\") or not hint.isprintable()):
            raise AssetPlanError(f"Asset {index}: use a project-relative {folder}/name.{ext} path")
        # Only the basename affects the result. The local generator determines
        # the actual directory and encoding, regardless of the proposed extension.
        stem = re.sub("[^A-Za-z0-9_-]+", "_", Path(hint).stem).lstrip("_-")[:48]
        name = f"{folder}/{stem or f'{kind}_{index}'}.{ext}"
        normalized.append({**item, "path": name})
        if kind == "concept" and path:
            concepts[path] = name
        if path and path != name and ("/" in path or "." in path):
            aliases[path] = name
    for item in normalized:
        if item["kind"] == "model" and isinstance(item.get("image"), str):
            item["image"] = concepts.get(item["image"], item["image"])
    if aliases:
        pattern = "|".join(map(re.escape, sorted(aliases, key=len, reverse=True)))
        design = re.sub(rf"(?<![\w./-])(?:{pattern})(?![\w/-])", lambda m: aliases[m[0]], design)
    return normalized, design


def _asset_request(item, provider, *, external_3d=False, auto_rig=False):
    if not isinstance(item, dict):
        raise ValueError("Expected an asset object")
    kind, path = item.get("kind"), item.get("path")
    folder, ext = _asset_location(kind)
    allowed = {"kind", "path", "prompt"}
    if kind == "model":
        allowed.update(("image", "rig", "parts", "face_camera", "anchor"))
    elif kind == "sprite":
        allowed.update(("frames", "role"))
        if item.get("role", "actor") not in ("actor", "target", "effect", "variant"):
            raise ValueError("Use sprite role actor, target, effect or variant")
    elif kind == "sfx":
        allowed.add("preset")
    if item.keys() - allowed:
        raise ValueError("Allowed asset fields: " + ", ".join(sorted(allowed)))
    image = kind in ("sprite", "background", "concept")
    if not isinstance(path, str) or not re.fullmatch(rf"{folder}/[A-Za-z0-9][A-Za-z0-9_-]{{0,47}}\.{ext}", path):
        raise ValueError(f"Use {folder}/name.{ext} with a 1-48 character ASCII filename")
    frames = _integer(item.get("frames", 1), 1, 8 if kind == "sprite" else 1, "frames")
    prompt = item.get("prompt", Path(path).stem)
    preset = item.get("preset", "coin")
    if not isinstance(prompt, str) or not prompt.strip() or len(prompt) > 240 or not prompt.isprintable():
        raise ValueError("Use a short prompt (up to 240 characters)")
    if re.search(r"[a-zA-Z][\w+.-]*://", prompt):
        raise ValueError("Describe the asset without URLs")
    if preset not in _PRESETS:
        raise ValueError("Unknown sound preset. Choose one of: " + ", ".join(_PRESETS))
    if kind == "model":
        if not external_3d or "prompt" not in item:
            raise ValueError("A model needs External 3D and a visual prompt")
        rig = item.get("rig", False)
        if type(rig) is not bool or (rig and not auto_rig):
            raise ValueError("Rigging requires the Auto-rig option and a boolean rig flag")
        if type(item.get("face_camera", False)) is not bool:
            raise ValueError("face_camera must be boolean")
        if rig and item.get("face_camera"):
            raise ValueError("Use face_camera only for static props, not rigged actors")
        if "anchor" in item and (not isinstance(item["anchor"], str)
                                 or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,47}", item["anchor"])):
            raise ValueError("Use a short ASCII scene entity name for anchor")
        if "parts" in item:
            parts = item["parts"]
            if not isinstance(parts, list) or not 1 <= len(parts) <= 8 or not all(
                    isinstance(p, str) and len(p) <= 32 and re.fullmatch(r"[a-z][a-z0-9]*(?:_[a-z0-9]+)*", p)
                    for p in parts):
                raise ValueError("Use 1..8 lowercase snake_case physical part IDs of up to 32 characters")
        return path, "genesis_generate_3d_asset", dict(prompt=prompt, provider="external", auto_rig=rig)
    if kind == "concept":
        if provider != "external" or "prompt" not in item:
            raise ValueError("Concepts require External artwork and a visual prompt")
        # Preserve a high-resolution, single view. It is not a 64px runtime sprite.
        return path, "genesis_generate_image", dict(kind="sprite", prompt=prompt, frames=1, width=768,
                                                    height=768, remove_bg=False, provider=provider)
    if image:
        width, height = (64 * frames, 64) if kind == "sprite" else (_WIDTH, _HEIGHT)
        return path, "genesis_generate_image", dict(kind=kind, prompt=prompt, frames=frames, width=width,
                                                    height=height, remove_bg=kind == "sprite", provider=provider)
    # Never parse model text as ABC (duration multipliers can be arbitrarily large).
    return path, "genesis_generate_audio", dict(audio_type=kind, preset=preset)


def _check_asset_image(path, args, *, legacy_strip=False, concept=False):
    # Inspect the actual staged file, never a provider-supplied path or dimensions.
    try:
        with Image.open(path, formats=["PNG"]) as image:
            if image.size != (args["width"], args["height"]) or image.n_frames != 1:
                raise ValueError
            image.verify()
        with Image.open(path, formats=["PNG"]) as image:
            pixels = image.convert("RGBA")
    except Exception:
        raise ValueError(f"Expected one valid {args['width']}x{args['height']} PNG") from None

    if concept:
        if not pixels.getbbox() or not any(lo != hi for lo, hi in pixels.convert("RGBa").getextrema()[:3]):
            raise ValueError("Expected a nonblank character concept PNG")
        return
    if args["kind"] == "background":
        *rgb, alpha = pixels.getextrema()
        if alpha != (255, 255) or not any(lo != hi for lo, hi in rgb):
            raise ValueError("Expected a nonblank opaque background PNG")
        return

    side = args["height"]
    frames = set()
    for i in range(args["frames"]):
        cell = pixels.crop((side * i, 0, side * (i + 1), side))
        alpha = cell.getchannel("A")
        histogram = alpha.histogram()
        # Allow a faint resampling fringe, but no solid pixels crossing the
        # cell boundary or nearly invisible specks standing in for a pose.
        bounds = alpha.point(lambda a: 255 if a >= 16 else 0).getbbox()
        # Earlier one-row Studio strips sometimes touched the top of the texture.
        # Left/right gutters are still required to separate the cells.
        if (not bounds or bounds[0] == 0 or bounds[2] == side
                or (not legacy_strip and (bounds[1] == 0 or bounds[3] == side))
                or histogram[0] < side or sum(histogram[128:]) < 16):
            raise ValueError(f"Sprite frame {i + 1} needs a visible subject and transparent background")
        frames.add(cell.convert("RGBa").tobytes())  # Ignore RGB hidden in transparent pixels.
    if args["frames"] > 1 and len(frames) == 1:
        raise ValueError("Expected different poses in a horizontal sprite sheet")


def _external_image(server, args):
    # Never pass provider stdout/stderr, server messages or exception text to the
    # editor or a model repair. A successful procedural fallback is not success.
    try:
        result = server.call_tool("genesis_generate_image", args)
    except Exception:
        result = None
    if (not isinstance(result, dict) or result.get("ok") is not True
            or result.get("provider") != "external" or result.get("fallback")):
        from studio_providers import failure_message
        if isinstance(result, dict) and result.get("error_code") == "sheet_layout":
            raise ValueError("External image downloaded. " + failure_message(result))
        raise ValueError("External image generation failed. " + failure_message(result))


def validate_assets(project, requests, *, provider="procedural", external_3d=False, auto_rig=False,
                    approved_concept=False):
    """Check the entire plan before the first provider call, including cross-asset references."""
    if provider not in ("procedural", "external"):
        raise ValueError("Image provider must be procedural or external")
    if not isinstance(requests, list) or len(requests) > _MAX_ASSETS:
        raise AssetPlanError(f"assets must be an array of at most {_MAX_ASSETS} requests")
    if not requests:
        return []
    if project.is_symlink() or not project.is_dir():
        raise ValueError("Expected a project directory, not a symbolic link")
    checked = []
    for index, item in enumerate(requests, 1):
        try:
            checked.append(_asset_request(item, provider, external_3d=external_3d, auto_rig=auto_rig))
        except ValueError as exc:
            raise AssetPlanError(f"Asset {index}: {exc}") from None
    if provider == "external" and sum(tool == "genesis_generate_image" for _, tool, _ in checked) > _MAX_EXTERNAL_IMAGES:
        raise AssetPlanError(f"Use at most {_MAX_EXTERNAL_IMAGES} external images per draft.")
    models = [item for item in requests if item["kind"] == "model"]
    if len(models) > _MAX_MODELS:
        raise AssetPlanError(f"Use at most {_MAX_MODELS} models per draft.")
    concepts = {item["path"]: item["prompt"] for item in requests if item["kind"] == "concept"}
    refs = [m["image"] for m in models if "image" in m]
    if provider == "external" and any(m.get("rig") and "image" not in m for m in models):
        raise AssetPlanError("With External artwork, each rigged model needs a front-view concept in this draft.")
    if any(not isinstance(ref, str) or ref not in concepts for ref in refs):
        raise AssetPlanError("Model image must reference a concept requested in this draft, never an existing file.")
    if len(models) > 1 and any("parts" not in model for model in models):
        raise AssetPlanError('Multiple GLBs require "parts" on every model. Assign each physical part to one GLB.')
    parts = set()
    anchors = set()
    descriptions = set()
    for model in models:
        for part in model.get("parts", []):
            if part in parts:
                raise AssetPlanError(f"Duplicate part '{part}'. Give it one owner and omit it from other prompts.")
            parts.add(part)
        if "anchor" in model:
            anchor = model["anchor"]
            if anchor in anchors:
                raise AssetPlanError(f"Duplicate anchor '{anchor}'. Give each interaction pivot a unique name.")
            anchors.add(anchor)
        # Image-to-3D may ignore the model prompt. Renaming a concept or requesting
        # rigging does not make a second copy of the same subject a distinct asset.
        source = concepts[model["image"]] if "image" in model else model["prompt"]
        description = " ".join(source.casefold().split())
        if description in descriptions:
            raise AssetPlanError("Duplicate model description or concept. Generate once and instance the same GLB.")
        descriptions.add(description)
    if set(concepts) != set(refs) and not (approved_concept and len(requests) == len(concepts) == 1):
        raise AssetPlanError("Only request a concept if it is used as a model reference.")
    paths = [path for path, _, _ in checked]
    if len({path.lower() for path in paths}) != len(paths):
        raise AssetPlanError("Duplicate asset path. Use a distinct filename for each asset.")
    for path in paths:
        dest = project / path
        if dest.parent.is_symlink() or dest.is_symlink() or dest.exists():
            raise AssetPlanError(f"Cannot replace existing asset or use a symlink: {path}")
    return checked


def recover_image(project, item, output, byte_limit):
    """Process a downloaded original without going through a generation endpoint."""
    import genesis_asset_hub as hub
    from studio_providers import failure_message

    (path, tool, args), = validate_assets(project, [item], provider="external", approved_concept=True)
    if tool != "genesis_generate_image" or output.is_symlink() or output.stat().st_nlink != 1:
        raise ValueError("Expected a single downloaded image.")
    try:
        image = hub.normalize_external_png(output, args["width"], args["height"], args["kind"], args["frames"],
                                           remove_bg=args["remove_bg"])
        image.save(output, format="PNG")
        hub.finish_image(output, args["kind"], args["remove_bg"])
    except hub._ProviderError as exc:
        raise ValueError(failure_message({"error_code": str(exc)})) from None
    _check_asset_image(output, args, concept=item["kind"] == "concept")
    if output.stat().st_size > byte_limit:
        raise ValueError("Generated assets exceed 8 MiB")
    dest = project / path
    dest.parent.mkdir(exist_ok=True)
    os.link(output, dest, follow_symlinks=False)


def generate_assets(server, project: Path, requests: list, report, *, provider="procedural",
                    image_options=None, byte_limit=MAX_MEDIA_BYTES) -> list[str]:
    """Generate one local batch or an approved image. Models have their own GLB checks."""
    checked = validate_assets(project, requests, provider=provider, approved_concept=image_options is not None)
    if not checked:
        return []
    paths = [path for path, _, _ in checked]

    try:
        with tempfile.TemporaryDirectory(dir=project, prefix=".studio-assets-") as temp:
            remaining = byte_limit
            for item, (path, tool, args) in zip(requests, checked):
                image = tool == "genesis_generate_image"
                external = image and provider == "external"
                report(f"Generating {path} " + ("with external image provider" if external else "locally"))
                staged = Path(temp) / Path(path).name
                args["out_path" if image else "out_wav"] = str(staged)
                if external:
                    _external_image(server, dict(args, **(image_options or {"max_credits": 30})))
                else:
                    _call(server, tool, **args)
                if staged.is_symlink() or not staged.is_file() or staged.stat().st_nlink != 1 or not staged.stat().st_size:
                    raise ValueError(f"Missing generated asset: {path}")
                remaining -= staged.stat().st_size
                if remaining < 0:
                    raise ValueError("Generated assets exceed 8 MiB")
                if image:
                    _check_asset_image(staged, args, concept=item["kind"] == "concept")

            # Same filesystem: link publishes each complete file without replacing an
            # existing entry, even if a target appeared while the generator was running.
            for path in paths:
                dest = project / path
                dest.parent.mkdir(exist_ok=True)
                fd = os.open(dest.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
                try:
                    os.link(Path(temp) / dest.name, dest.name, dst_dir_fd=fd, follow_symlinks=False)
                finally:
                    os.close(fd)
    except OSError as exc:
        raise ValueError(f"Cannot create asset: {exc.strerror}") from None
    return paths
