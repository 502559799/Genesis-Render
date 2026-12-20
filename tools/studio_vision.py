"""Vision contracts for the Game Agent. Reflection is not device availability."""

import re

if __package__:
    from .genesis_cli import strip_lua_comments_and_strings
else:
    from genesis_cli import strip_lua_comments_and_strings


COMPONENTS = {"CameraCapture": "camera_capture", "FaceTracker": "face_tracker", "HandTracker": "hand_tracker"}
_CORE = {
    "CameraCapture": ("live", "status"),
    "FaceTracker": ("tracked", "mouth_position", "face_direction", "puckering"),
    "HandTracker": ("tracked", "index_tip", "pinch", "gesture"),
}
_SIGNALS = {
    "FaceTracker": {"mouth_position", "face_direction", "puckering", "mouth_open", "blink",
                    "pucker", "funnel", "jaw_open", "smile", "landmark", "blendshape"},
    "HandTracker": {"index_tip", "pinch", "gesture", "openness", "velocity", "handedness", "landmark"},
}

# The planner can declare less obvious interactions. These explicit requests
# must survive even a plan that silently substitutes the scaffold's controls.
_CAMERA = re.compile(r"摄像头|前置相机|实拍画面|相机取景|web\s*cam|camera[_ ]?capture|"
                     r"(?:live|real|device|front)[ -]camera|camera (?:feed|input|stream)", re.I)
_PUCKER = re.compile(r"嘟[起个]?嘴|噘嘴|撅嘴|抿嘴|pucker|pout(?:ing)? lips", re.I)
_MOUTH = re.compile(r"嘴(?:巴|部|唇)?的?(?:位置|坐标)|mouth[_ ]position", re.I)
_DIRECTION = re.compile(r"(?:脸部?|面部|头部)的?(?:朝向|方向)|face[_ ]direction", re.I)
_FACE = re.compile(r"(?:人脸|脸部|面部|表情|头部|嘴部|唇部)(?:识别|检测|追踪|跟踪|控制|关键点|捕捉)|"
                   r"face[_ -]?track|facial tracking|face_direction|mouth_position|"
                   r"blendshape|眨眼控制|张嘴控制", re.I)
_HAND = re.compile(r"手(?:部|指|势)(?:识别|检测|追踪|跟踪|控制|关键点|捕捉)|"
                   r"hand[_ -]?track|hand gesture|gesture recognition|指尖追踪", re.I)
_NEGATED = re.compile(r"(?:触屏|触摸|滑动|双指)手势|(?:不要|不需要|无需|不用|禁用|移除|关闭|去掉)(?:使用|启用|调用|接入|用)?\s*"
                      r"(?:摄像头|前置相机|人脸追踪|手势识别)|"
                      r"\b(?:no|without|disable|remove) (?:a |the )?(?:webcam|camera capture|face tracking|hand tracking)", re.I)

PLAN = """
vision_api contains ONLY reflected Player bindings; it does not establish camera permission or live tracking.
For real camera, face or hand input include "vision" in the plan: an array of the required type names
CameraCapture, FaceTracker and/or HandTracker. Include CameraCapture for either tracker. Otherwise omit it.
Do not add a physical camera for a virtual scene camera, touch gestures or character animation.
Never substitute keyboard, mouse, a video, generated background or synthetic tracking for a requested live input.
Mark each real camera/tracking requirement check:null for manual review; keep independent UI checks separate.
Headless playtest can test offline UI, game state and synthetic face samples only. Do not claim a live test
or request photos. Do not plan opaque art covering a live feed. If removing camera input set "vision":[].
"""

TEST_RULES = """
Vision overrides the sample keyboard actions. Headless playtest has NO camera; never access hardware,
invent tracking, fake a pass or expose frames/landmarks in snapshots. Test a real start/help/retry UI
transition (e.g. click_button start, then wait), showing an informative no-camera screen and actual game
objects. Never require a live signal to run these technical checks. Live controls need separate manual review.
For FaceTracker only, an additional headless input can replay synthetic detector samples. Prefer a neutral
sample then a pucker when relevant: {"type":"vision_face","tracked":true,"x":0.4,"y":0.5,"pucker":0.9,"frames":3}
or {"type":"vision_face","tracked":false,"frames":2} for loss. x,y,pucker are numbers in 0..1, BEFORE
mirroring; no release tick. This tests wiring, never the real detector, camera, pose or user acceptance.
"""

BUILD = """
Implement the required vision components in scenes/main.scene.json on named entities alongside the scene
camera. Use exactly one enabled components.camera_capture (device, width, height, fps, inference_fps, mirror,
background). For a live backdrop use background:true, no opaque covering artwork. Add components.face_tracker
(source, pucker_threshold) and/or components.hand_tracker (source, hand_index) only as required. Omit source
or use "" for the sole capture, otherwise use its exact entity name. Never serialize transient output.
Use literal node:get("CameraCapture") etc. in reachable Lua; e.g. local node=world:find("Vision")
local cam=node:get("CameraCapture"). Read cam.live and show cam.status when unavailable. For trackers use
local face=node:get("FaceTracker") or local hand=node:get("HandTracker"). Require tracker.tracked and a
valid source (cam.live or cam.status=="replay"); replay is synthetic, NOT live. Use the same gameplay path
for both. Read signals every update and clear active input on loss (tracking outputs reset).
Use only reflected api.types members. face.mouth_position is normalized top-left viewport space, already
mirrored and aspect-filled: multiply x/y by engine.renderer.width/height ONCE. face.face_direction.x/y point
right/down. face.puckering is boolean; for continuous strength use face:blendshape('mouthPucker').
Use face:landmark(index) for a zero-based point. Both methods can return nil. Use hand.index_tip,
hand.pinch or hand.gesture for hand input.
Do not replace requested controls with keys, timers or mock input. Never save or transmit camera images.
""" + TEST_RULES

MANUAL = ("Vision: headless technical checks only. Live camera and tracking NOT verified. "
          "Manual review required with permission on a device: check the live view, requested controls, "
          "alignment, tracking loss and denied access. No screenshot sent for model review.")


def required(prompt, declared=()):
    if not isinstance(prompt, str):
        raise ValueError("Invalid Vision request text.")
    if not isinstance(declared, (list, tuple)) or any(not isinstance(t, str) or t not in COMPONENTS for t in declared):
        raise ValueError("vision must list only CameraCapture, FaceTracker or HandTracker.")
    names = set(declared)
    text = _NEGATED.sub("", prompt)
    camera = _CAMERA.search(text)
    if (_FACE.search(text) or _PUCKER.search(text)
            or camera and re.search(r"人脸|脸部|脸的|头部|嘴|眨眼|\bface\b|blink|mouth|facial", text, re.I)):
        names.add("FaceTracker")
    if _HAND.search(text) or camera and re.search(r"手势|手部|指尖|\bhand\b|pinch", text, re.I):
        names.add("HandTracker")
    if camera or names:
        names.add("CameraCapture")
    return [t for t in COMPONENTS if t in names]


def require_api(api, names):
    missing = []
    for name in names:
        info = api["types"].get(name)
        if not info:
            missing.append(name)
            continue
        missing.extend(f"{name}.{key}" for key in _CORE[name] if key not in info.get("properties", ()))
        if name == "FaceTracker":
            methods = {m.partition("(")[0] for m in info.get("methods", ())}
            missing.extend(f"{name}:{m}" for m in ("blendshape", "landmark") if m not in methods)
    if missing:
        raise RuntimeError("Vision unavailable in the current GenesisPlayer: missing " + ", ".join(missing)
                           + ". Rebuild/select a Vision-enabled Player. Keyboard simulation cannot verify live input.")


def manual_brief(brief, parts):
    """Never let a snapshot delta satisfy a live requirement, even in a saved brief."""
    if not brief:
        return brief
    def live(text):
        return required(text) or _MOUTH.search(text) or _DIRECTION.search(text)

    manual = {part["id"] for part in parts if live(part["text"])}
    requirements = []
    for req in brief["requirements"]:
        signal = (req["check"] or {}).get("field", "")
        if (req["source"] in manual or live(req["acceptance"]) or
                re.search(r"tracked|pucker|camera|mouth|gesture|pinch|blink|landmark|^live$", signal, re.I)):
            req = dict(req, check=None)
        requirements.append(req)
    return dict(brief, requirements=requirements)


def scene_types(scene):
    return [name for name, key in COMPONENTS.items() if any(
        isinstance(e, dict) and isinstance(e.get("components"), dict) and key in e["components"]
        for e in scene.get("entities", []))]


def check_bindings(scene, scripts, names, prompt):
    """Check wiring, not runtime behavior. Reject inert scenes, comments and string examples."""
    entities = [e for e in scene["entities"] if isinstance(e, dict) and isinstance(e.get("components"), dict)]
    captures = []
    for name in names:
        key = COMPONENTS[name]
        active = [(e.get("name"), e["components"][key]) for e in entities
                  if isinstance(e["components"].get(key), dict) and e["components"][key].get("enabled", True) is True]
        if not active:
            raise ValueError(f"Vision requires enabled components.{key} in the entry scene, not simulated input.")
        if name == "CameraCapture":
            captures = [entity for entity, _ in active]
            if len(captures) != 1 or not captures[0]:
                raise ValueError("Vision needs one named, enabled CameraCapture in the entry scene.")
        elif any(cfg.get("source", "") not in ("", *captures) for _, cfg in active):
            raise ValueError(f"{name}.source must name the active CameraCapture or be empty.")

    code = [(s, strip_lua_comments_and_strings(s)) for s in scripts]
    for name in names:
        # Keep literal component arguments while excluding calls in non-code.
        get = re.compile(rf"""(\b\w+)\s*=\s*[^;=\n]*?(?P<call>:\s*get)\s*\(\s*(?P<q>['"]){name}(?P=q)\s*\)""")
        members = set()
        for raw, masked in code:
            for match in get.finditer(raw):
                if not masked.startswith(match[1], match.start()) or masked[match.start("call")] != ":":
                    continue
                members.update(re.findall(rf"\b{match[1]}\s*[.:]\s*(\w+)", masked))
                if name == "FaceTracker":
                    pucker = rf"""\b{match[1]}\s*:\s*blendshape\s*\(\s*(['"])mouthPucker\1\s*\)"""
                    if any(masked.startswith(match[1], m.start()) for m in re.finditer(pucker, raw)):
                        members.add("blendshape('mouthPucker')")
        if name == "CameraCapture":
            needed = {"live", "status"}
        else:
            needed = {"tracked"}
            signals = _SIGNALS[name]
            if name == "FaceTracker":
                if _PUCKER.search(prompt):
                    signals = {"puckering", "pucker", "blendshape('mouthPucker')"}
                if _MOUTH.search(prompt):
                    needed.add("mouth_position")
                if _DIRECTION.search(prompt):
                    needed.add("face_direction")
            if not members.intersection(signals):
                raise ValueError(f'Use local tracker=node:get("{name}") and drive gameplay with its real signal: '
                                 + ", ".join(sorted(signals)) + ".")
        if not needed.issubset(members):
            raise ValueError(f'Use local component=node:get("{name}") and read {", ".join(sorted(needed))} '
                             "on that variable in reachable Lua.")
