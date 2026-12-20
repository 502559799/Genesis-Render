"""Source-linked Game Studio design review and bounded, data-only state checks."""

import json
import math
import re


RULES = """
In the SAME design object include a required "brief" with this exact structure:
{"goal":"player objective","loop":"core loop","controls":"inputs and feedback",
 "outcome":"scoring, win/loss or progression","visuals":"camera, style, key subjects",
 "assumptions":["one inferred choice"],"requirements":[
 {"source":1,"acceptance":"what the user can observe","check":{"field":"score","op":"increase"}},
 {"source":2,"acceptance":"what to inspect manually","check":null}]}
Use the user's language, including when editing. Brief strings are single lines of at most 240 characters.
Use 0..6 assumptions. Cover EVERY numbered request_parts id at least once, up to 24 requirements total.
Do not treat examples as requests. Separate multiple constraints, including exclusions and exact numbers.
For edits describe changes and what must stay; distinguish user requests from assumptions.
Use checks for gameplay features observable together in ONE short input sequence. A check compares a real
top-level scalar __GENESIS_PLAYTEST__.snapshot field before input with its value immediately after input.
Ops: increase/decrease (numbers), changed (same type), becomes (add "value": boolean, number or short string;
the previous value MUST differ). Fields are ASCII identifiers. No expressions or nested paths.
Use null for visual, subjective, sustained or otherwise unobservable criteria. Do not invent a pass flag.
"""

BUILD_RULES = """
The reviewed brief is binding. Implement every requirement, including manual ones. Do not revise criteria.
Expose checked fields from real gameplay state in snapshot() both before and after input. Provide a single
action sequence that satisfies all checks at its end. Never fake checks using timers or test-only state.
"""

FIELDS = ("goal", "loop", "controls", "outcome", "visuals")


def request_parts(prompt):
    # Keep decimal points and compound controls intact. Bound the number of
    # references without dropping the end of a long request.
    split = r"[\r\n]+|(?<=[。，！？；;!?])(?![。，！？；;!?])|(?<=[.,])\s+"
    parts = [part.strip() for part in re.split(split, prompt) if part.strip()]
    if len(parts) > 16:
        parts = parts[:15] + ["\n".join(parts[15:])]
    return [{"id": i, "text": text} for i, text in enumerate(parts, 1)]


def _text(value):
    return isinstance(value, str) and 0 < len(value) <= 240 and value.strip() and value.isprintable()


def _number(value):
    return type(value) in (float, int) and -1e15 <= value <= 1e15 and math.isfinite(value)


def _check_spec(check):
    if check is None:
        return
    if not isinstance(check, dict) or check.get("op") not in ("increase", "decrease", "changed", "becomes"):
        raise ValueError("Each check must be null or a supported snapshot comparison")
    key = check.get("field")
    if not isinstance(key, str) or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]{0,63}", key):
        raise ValueError("check.field must be a top-level ASCII identifier")
    if check["op"] == "becomes":
        value = check.get("value")
        if set(check) != {"op", "field", "value"} or not (_text(value) or _number(value) or type(value) is bool):
            raise ValueError("becomes needs only field, op and a scalar value")
    elif set(check) != {"op", "field"}:
        raise ValueError("Only becomes accepts a value")


def validate(brief, parts):
    if not isinstance(brief, dict) or set(brief) != {*FIELDS, "assumptions", "requirements"}:
        raise ValueError("Expected brief with goal, loop, controls, outcome, visuals, assumptions and requirements")
    for name in FIELDS:
        if not _text(brief[name]):
            raise ValueError(f"brief.{name} must be one nonempty printable line (max 240 chars)")
    assumptions = brief["assumptions"]
    if not isinstance(assumptions, list) or len(assumptions) > 6 or not all(map(_text, assumptions)):
        raise ValueError("Expected 0..6 brief.assumptions, one line each")
    requirements = brief["requirements"]
    if not isinstance(requirements, list) or not 1 <= len(requirements) <= 24:
        raise ValueError("Expected 1..24 brief.requirements")
    missing = {item["id"] for item in parts}
    fields = {}
    for req in requirements:
        if (not isinstance(req, dict) or set(req) != {"source", "acceptance", "check"}
                or not _text(req["acceptance"]) or type(req["source"]) is not int
                or not 1 <= req["source"] <= len(parts)):
            raise ValueError("Each requirement needs a valid integer source id, acceptance text and check")
        missing.discard(req["source"])
        _check_spec(req["check"])
        check = req["check"]
        if check:
            field = check["field"]
            previous = fields.setdefault(field, {})
            op = check["op"]
            if op == "becomes":
                target = check["value"]
                if "becomes" in previous and (previous[op] != target or _number(previous[op]) != _number(target)):
                    raise ValueError(f"Conflicting final values for {field} in one playtest")
            previous[op] = check.get("value")
            if (("increase" in previous and "decrease" in previous) or
                    ("becomes" in previous and not _number(previous["becomes"]) and
                     ("increase" in previous or "decrease" in previous))):
                raise ValueError(f"Conflicting comparisons for {field} in one playtest")
    if missing:
        raise ValueError(f"Missing acceptance criteria for request_parts {sorted(missing)}")
    return brief


def comparison(check):
    if not check:
        return "manual"
    label = f'{check["field"]} {check["op"]}'
    if "value" in check:
        label += " " + json.dumps(check["value"], ensure_ascii=False)
    return label


def describe(brief, parts=None):
    lines = [f"{key.title()}: {brief[key]}" for key in FIELDS]
    lines.extend(f"Assumption: {a}" for a in brief["assumptions"])
    if not any(req["check"] for req in brief["requirements"]):
        lines.append("All criteria are manual. Technical playtests alone cannot confirm these requirements.")
    if parts:
        lines.extend(f'\n#{p["id"]}  {p["text"]}' for p in parts)
    for i, req in enumerate(brief["requirements"], 1):
        lines.append(f'R{i} (#{req["source"]}) [{comparison(req["check"])}] {req["acceptance"]}')
    return "\n".join(lines)


def evaluate(brief, before, after):
    """Do not return arbitrary game state to the Editor or the repair model."""
    if not brief:
        return []
    passed = []
    for i, req in enumerate(brief["requirements"], 1):
        check = req["check"]
        if check is None:
            continue
        field, op = check["field"], check["op"]
        a, b = before.get(field), after.get(field)
        numeric = _number(a) and _number(b)
        comparable = numeric or type(a) is type(b) and type(a) in (bool, str)
        if op == "increase":
            ok = numeric and b > a
        elif op == "decrease":
            ok = numeric and b < a
        elif op == "changed":
            ok = comparable and a != b
        else:
            target = check["value"]
            ok = comparable and a != b and (type(b) is type(target) or numeric and _number(target)) and b == target
        if not ok:
            raise ValueError(f"R{i} failed: expected {comparison(check)}. Check snapshot fields, gameplay and inputs.")
        passed.append(f"R{i}")
    return passed
