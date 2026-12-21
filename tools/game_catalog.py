"""The offline Lua catalog embedded in the native Editor is also the CLI and Agent source."""

import json
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parent / "game_templates"
CATALOG = json.loads((ROOT / "catalog.json").read_text(encoding="utf-8"))
TEMPLATES = {item["id"]: item for item in CATALOG["templates"]}
MODULES = CATALOG["modules"]
REUSABLE = {k: v for k, v in MODULES.items() if k not in ("studio", "level1_data")}


def selected(names):
    if (not isinstance(names, list) or any(not isinstance(n, str) or n not in REUSABLE for n in names)
            or len(names) != len(set(names))):
        raise ValueError("Select distinct gameplay modules from: " + ", ".join(REUSABLE))
    return names


def library(name):
    if name not in MODULES or not re.fullmatch("[a-z][a-z0-9_]*", name):
        raise ValueError("Unknown template module")
    return ROOT / "lib" / (name + ".lua")


def settings(template):
    # Keep native Studio::read / Update & Play compatible with all Lua scaffold paths.
    config = dict(archetype=template, difficulty=1.0, points=10, speed=1.0, theme="neon")
    header = "-- Genesis Studio v1 " + json.dumps(config, sort_keys=True, separators=(",", ":"))
    return header + "\n" + library("studio").read_text(encoding="utf-8")
