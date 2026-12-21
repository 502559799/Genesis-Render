"""Scene-first UI contracts for reviewed Game Agent drafts and isolated Player replays."""

from collections import Counter
import re

if __package__:
    from . import studio_revision as rev
    from .genesis_cli import strip_lua_comments_and_strings
else:
    import studio_revision as rev
    from genesis_cli import strip_lua_comments_and_strings


KINDS = ("panel", "label", "button", "image", "progress_bar", "toggle", "slider", "text_input")
PLAN = """
For ui_policy=components include "scene_ui":{"widgets":{"score":"label","start":"button"},
"probe":"score","prefabs":[]} in the plan. Replace these examples with the actual persistent controls,
using unique ASCII IDs (letters/digits/_/- up to 48) and kinds: """ + ", ".join(KINDS) + """.
Include a non-panel probe visible on opening or after the scripted actions. Use the scene for all permanent
HUD, menus, buttons and results, even if the seed draws them in Lua. Do not select lib.pads in this mode.
For repeated UI groups plan reusable prefabs as paths like "prefabs/stat_card.prefab.json".
For ui_policy=preserve keep existing scene UI, prefab instances and their order intact. Leave existing
script UI alone; do not migrate it. Use new UI nodes for new controls. Do not replan a protected UI.
"""
BUILD = """
Use the supplied scene_schema and scene_ui contract. Place controls on named entities with BOTH
components.ui_layout and components.ui_widget. Use stable ui_widget.id for every planned control.
To add nodes without rewriting the scene use {"path":"scenes/main.scene.json","append_entities":[...]}.
For each planned UI prefab create a file via edits[].content (JSON text, prefab_version 1, only UI
components, root first), instance via entity.prefab.source, customize IDs with overrides e.g.
{"Value":{"ui_widget":{"id":"hp"}}}. Reuse the same file; do not assign shared IDs across instances.
On ui_policy=components replace the seed's immediate menus, labels, panels and buttons, including in
reachable helper modules. Lua uses genesis.ui_clicked("start"), genesis.ui_visible("Results",bool),
genesis.ui_text("score",text), genesis.ui_changed(id), genesis.ui_value(id) etc. Use dot notation.
Do not draw over the same controls or rewrite their authored layout in tick. Keep touch targets inside
the safe area. Only gameplay images/sprite frames and joystick still need game_ui:begin(). For playtests
use click_button with a stable ID. The probe must be visible at boot or after actions.
On ui_policy=preserve do not modify existing UI definitions, parent links, order or prefab files.
"""


def contract(value):
    if not isinstance(value, dict) or value.keys() - {"widgets", "probe", "prefabs"}:
        raise ValueError("Return scene_ui with widgets, probe and prefabs.")
    widgets, probe = value.get("widgets"), value.get("probe")
    if (not isinstance(widgets, dict) or not 1 <= len(widgets) <= 128 or
            any(not isinstance(key, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,48}", key) or kind not in KINDS
                for key, kind in widgets.items())):
        raise ValueError("scene_ui.widgets needs 1..128 stable IDs mapped to supported UIWidget kinds.")
    if not isinstance(probe, str) or probe not in widgets or widgets[probe] == "panel":
        raise ValueError("scene_ui.probe must identify a visible non-panel widget from scene_ui.widgets.")
    files = value.get("prefabs", [])
    if (not isinstance(files, list) or len(files) > 12 or
            any(not isinstance(p, str) or not rev.PREFAB.fullmatch(p) for p in files) or
            len({p.lower() for p in files}) != len(files)):
        raise ValueError("Use up to 12 distinct prefabs/name.prefab.json paths for scene_ui.prefabs.")
    return dict(widgets=widgets, probe=probe, prefabs=files)


def describe(ui):
    controls = ", ".join(f"{key} ({kind})" for key, kind in ui["widgets"].items())
    return (f"Scene UI: {controls}\nVisible replay probe: {ui['probe']}"
            + ("\nUI prefabs: " + ", ".join(ui["prefabs"]) if ui["prefabs"] else ""))


def authored(scene):
    """Ignore unrelated scene data. Keep instance overrides and relative order (paint/hit order)."""
    result = []
    for entity in scene.get("entities", []):
        if not isinstance(entity, dict):
            continue
        c = entity.get("components", {})
        if not isinstance(c, dict):
            continue
        if "ui_layout" in c or "ui_widget" in c or "prefab" in entity or "prefab" in c:
            if not isinstance(entity.get("name"), str) or not entity["name"]:
                raise ValueError("Use named scene entities for UI and prefab instances.")
            result.append([entity["name"], entity.get("parent"), c.get("ui_layout"), c.get("ui_widget"),
                           entity.get("prefab", c.get("prefab"))])
    return result


def protect(before, after):
    original = authored(before)
    if not original:
        return
    names = {row[0] for row in original}
    current = authored(after)
    if ([row for row in current if row[0] in names] != original or
            sum(isinstance(e, dict) and e.get("name") in names for e in after["entities"]) != len(original)):
        raise ValueError("Existing UI layout, hierarchy, style or prefab changed. Keep it intact or "
                         "ask the user to enable Edit or migrate UI on a new draft.")
    protected = {widget.get("id") or name for name, _, _, widget, _ in original if isinstance(widget, dict)}
    for name, _, _, widget, _ in current:
        if name not in names and isinstance(widget, dict) and (widget.get("id") or name) in protected:
            raise ValueError(f"New widget {name} shadows a protected UI ID.")


def _layout_writes(source):
    """Recognize direct component writes and local aliases, ignoring comments and strings."""
    code = strip_lua_comments_and_strings(source)
    layout = r"""(?:\.\s*UILayout\b|:\s*get\s*\(\s*['"]UILayout['"]\s*\))"""
    aliases = set()
    for match in re.finditer(r"(?:\blocal\s+(\w+)\s*=\s*[^;\n]*?)?" + layout, source):
        if code[match.start()].isspace():
            continue
        if match[1]:
            aliases.add(match[1])
        yield from _assignment(source, code, match.end())
    for alias in aliases:
        for match in re.finditer(rf"\b{alias}\b", code):
            yield from _assignment(source, code, match.end())


def _assignment(source, code, end):
    # Runtime visibility remains a gameplay concern. Leave unrelated Lua alone.
    match = re.match(r"\s*\.\s*(?!visible\b)\w+\s*=(?!=)[^;\n]*", code[end:])
    if match:
        yield source[end:end + match.end()].strip()


def protect_script(before, after):
    if Counter(_layout_writes(after)) - Counter(_layout_writes(before)):
        raise ValueError("Do not add or change UILayout assignments in Lua. Keep layout in the scene "
                         "or request Edit or migrate UI.")


def check_prefab(doc):
    if (not isinstance(doc, dict) or doc.get("prefab_version") != 1 or
            not isinstance(doc.get("entities"), list) or not 1 <= len(doc["entities"]) <= 128):
        raise ValueError("Expected prefab_version 1 and at most 128 UI entities.")
    names = set()
    for node in doc["entities"]:
        if not isinstance(node, dict) or node.keys() - {"name", "parent", "components"}:
            raise ValueError("Studio may create only UI prefab entities (name, parent, components).")
        name, parent, c = node.get("name"), node.get("parent"), node.get("components")
        if (not isinstance(name, str) or not name or "/" in name or name in names
                or (not names and parent) or (names and (not isinstance(parent, str) or parent not in names))):
            raise ValueError("Give UI prefab members unique names, with a single root first and parents before children.")
        if (not isinstance(c, dict) or c.keys() - {"ui_layout", "ui_widget"}
                or not isinstance(c.get("ui_layout"), dict) or not isinstance(c.get("ui_widget", {}), dict)):
            raise ValueError("UI prefabs require ui_layout and may contain only ui_layout and ui_widget.")
        names.add(name)


def check_sources(ui, linked):
    missing = set(ui["prefabs"]) - linked.keys()
    if missing:
        raise ValueError("Instance the planned UI prefab in the entry scene: " + ", ".join(sorted(missing)))
    if not any(isinstance(layout, dict) and isinstance(widget, dict)
               for path, document in linked.items() if path.endswith(".json")
               for _, _, layout, widget, _ in authored(document)):
        raise ValueError("Missing scene UI. Add named ui_layout + ui_widget entities or UI prefab instances.")
    for name, source in linked.items():
        if not name.endswith(".lua"):
            continue
        code = strip_lua_comments_and_strings(source)
        aliases = re.findall(r"\blocal\s+(\w+)\s*=\s*game_ui\b(?!\s*[.:])", code)
        receivers = "|".join(["game_ui", *aliases])
        match = re.search(rf"\b(?:{receivers})\s*[:.]\s*(button|label|panel|progressBar)\s*\(", code)
        if match:
            raise ValueError(f"{name}: replace immediate {match[1]} with scene UIWidget + genesis.ui_* binding. "
                             "Also remove the seed HUD; keep gameplay images and joystick only.")


def check_runtime(ui, samples):
    """Use pre-script entities, not a script's snapshot or a matching immediate-mode ID."""
    controls = samples[0].get("scene_ui")
    if not isinstance(controls, list):
        raise ValueError("Rebuild GenesisPlayer for authored scene_ui inspection.")
    if len(controls) > 512:
        raise ValueError("Too many authored widgets for Studio replay (maximum 512).")
    ids = {}
    for node in controls:
        key = node["id"]
        if not key or key in ids or not node["layout"]:
            raise ValueError(f"Scene UI needs a unique ID and ui_layout per UIWidget: {key!r}")
        ids[key] = node
    for key, kind in ui["widgets"].items():
        if key not in ids or ids[key]["kind"] != kind or not ids[key].get("explicit_id", True):
            raise ValueError(f"Missing authored {kind} with ui_widget.id={key}. Check scene and prefab overrides.")
    visible = set()
    for sample in samples:
        for widget in sample.get("ui_widgets", []):
            key = widget.get("id")
            if "entity_id" not in widget and widget.get("kind") in ("button", "panel", "label", "progress_bar"):
                raise ValueError("Immediate UI still present in replay; replace the template HUD with scene widgets.")
            if key not in ui["widgets"]:
                continue
            if (widget.get("entity_id") != ids[key]["entity_id"] or widget.get("kind") != ids[key]["kind"]):
                raise ValueError(f"Another widget shadows the authored control: {key}")
            if widget.get("kind") == "label" and not widget.get("label", "").strip():
                continue
            if widget.get("kind") == "image" and not widget.get("asset"):
                continue
            if widget.get("w", 0) >= 4 and widget.get("h", 0) >= 4:
                visible.add(key)
    if ui["probe"] not in visible:
        raise ValueError(f"Scene UI probe {ui['probe']} is not visible. Check anchors, size, clipping and inputs.")
    return sorted(visible)
