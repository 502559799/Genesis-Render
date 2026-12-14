#!/usr/bin/env python3
"""
Genesis-Bench & Self-Evolving Debug Protocol (Stage 5)

1. Self-Evolving Debug Protocol (`DebugProtocol`):
   - Bootstraps from `tools/debug_protocol/seed_protocol.json` into a persistent
     `.genesis-studio/debug_protocol.json` + auto-rendered `.genesis-studio/debug_protocol.md`.
   - Runs proactive pre-execution consistency rules (manifest, syntax/API, asset refs,
     no CommandBuffer allocation inside tick(), GameUI single begin(), sandbox hygiene).
   - Diagnoses static/runtime/playtest errors against reactive entries.
   - Records failure signatures across sessions and automatically promotes recurring
     signatures (>= threshold) into generalized reusable rules.

2. 6-Dimension Automated Playability Benchmark (`evaluate_project`):
   - Static & Contract Gate (15 pts)
   - Boot & Zero-Error Stability (20 pts)
   - Visual Non-Blank & Contrast Richness (20 pts)
   - Interactive Input & State/Visual Delta Responsiveness (20 pts)
   - Determinism & Reset Hygiene (10 pts)
   - Cross-Backend Rendering Parity (15 pts, single-backend or full 4-backend gl/vulkan/metal/webgpu)

Usage:
  python3 tools/genesis_bench.py eval <project_or_gpkg> [--backends metal | --all-backends] [--out report.json]
  python3 tools/genesis_bench.py suite <dir_or_gpkg>... [--all-backends] [--out-dir /tmp/bench_report]
  python3 tools/genesis_bench.py protocol inspect|proactive|diagnose|record|reset ...
"""

from __future__ import annotations

import argparse
import copy
import datetime
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parent.parent
SEED_PROTOCOL_PATH = REPO_ROOT / "tools" / "debug_protocol" / "seed_protocol.json"
DEFAULT_PROTOCOL_PATH = REPO_ROOT / ".genesis-studio" / "debug_protocol.json"

if str(REPO_ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "tools"))

import genesis_cli  # noqa: E402


# ---------------------------------------------------------------------------
# Self-Evolving Debug Protocol
# ---------------------------------------------------------------------------

class DebugProtocol:
    def __init__(self, protocol_path: Path | None = None):
        self.path = protocol_path or DEFAULT_PROTOCOL_PATH
        self.data = self._load_or_seed()

    def _load_or_seed(self) -> dict[str, Any]:
        if self.path.is_file():
            try:
                return json.loads(self.path.read_text(encoding="utf-8"))
            except Exception:
                pass
        return json.loads(SEED_PROTOCOL_PATH.read_text(encoding="utf-8"))

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps(self.data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        md_path = self.path.with_suffix(".md")
        md_path.write_text(self.render_markdown(), encoding="utf-8")

    def reset_to_seed(self) -> dict[str, Any]:
        self.data = json.loads(SEED_PROTOCOL_PATH.read_text(encoding="utf-8"))
        self.save()
        return self.data

    def render_markdown(self) -> str:
        lines = [
            "# Genesis Self-Evolving Debug Protocol",
            "",
            f"- Schema version: `{self.data.get('schema_version', 1)}`",
            f"- Generalization threshold: `{self.data.get('generalize_threshold', 2)}`",
            f"- Proactive rules: `{len(self.data.get('proactive_entries', []))}`",
            f"- Reactive patterns: `{len(self.data.get('reactive_entries', []))}`",
            f"- Promoted generalized rules: `{len(self.data.get('generalized_rules', []))}`",
            "",
            "## Proactive Pre-Execution Rules",
        ]
        for p in self.data.get("proactive_entries", []):
            lines.append(f"- `{p['id']}` ({p.get('severity', 'error')}): {p['description']}")
        lines.append("")
        lines.append("## Reactive Diagnostic Signatures")
        for r in self.data.get("reactive_entries", []):
            lines.append(f"- `{r['id']}` [{r.get('stage', 'runtime')}]: {r['root_cause']} -> Fix: {r['verified_fix']}")
        if self.data.get("generalized_rules"):
            lines.append("")
            lines.append("## Auto-Promoted Generalized Rules")
            for g in self.data["generalized_rules"]:
                lines.append(
                    f"- `{g['id']}` (seen {g.get('occurrences', 0)}x across {len(g.get('projects', []))} project(s)): "
                    f"{g['guidance']}"
                )
        return "\n".join(lines) + "\n"

    def diagnose(self, errors: list[str]) -> list[dict[str, Any]]:
        diagnostics: list[dict[str, Any]] = []
        reactive = self.data.get("reactive_entries", [])
        for err in errors:
            matched = None
            for entry in reactive:
                if re.search(entry["pattern"], err, re.IGNORECASE):
                    matched = entry
                    break
            if matched:
                diagnostics.append({
                    "error": err,
                    "code": matched["id"],
                    "stage": matched.get("stage", "runtime"),
                    "root_cause": matched["root_cause"],
                    "verified_fix": matched["verified_fix"],
                    "matched": True,
                })
            else:
                diagnostics.append({
                    "error": err,
                    "code": "NOVEL_ERROR",
                    "stage": "unknown",
                    "root_cause": "Unclassified failure pattern not yet in seed protocol.",
                    "verified_fix": "Inspect script/scene context, apply targeted fix, and record back to debug_protocol.",
                    "matched": False,
                })
        return diagnostics

    def record_session(
        self,
        project_name: str,
        errors: list[str],
        fixed: bool = True,
        fix_note: str = "",
    ) -> dict[str, Any]:
        diags = self.diagnose(errors)
        obs = self.data.setdefault("observations", {})
        promoted: list[dict[str, Any]] = []
        threshold = int(self.data.get("generalize_threshold", 2))
        now = datetime.datetime.now(datetime.timezone.utc).isoformat()

        for d in diags:
            code = d["code"]
            if code == "NOVEL_ERROR":
                # Derive deterministic bucket key from normalized error text
                norm = re.sub(r"[^a-zA-Z0-9]+", "_", d["error"][:48]).strip("_").upper() or "UNKNOWN"
                code = f"CUSTOM_{norm[:28]}"
            rec = obs.setdefault(code, {
                "occurrences": 0,
                "projects": [],
                "last_error": "",
                "fixes": [],
                "last_seen": now,
            })
            rec["occurrences"] = int(rec.get("occurrences", 0)) + 1
            if project_name and project_name not in rec["projects"]:
                rec["projects"].append(project_name)
            rec["last_error"] = d["error"]
            rec["last_seen"] = now
            if fix_note and fix_note not in rec["fixes"]:
                rec["fixes"].append(fix_note)
            elif d.get("verified_fix") and d["verified_fix"] not in rec["fixes"]:
                rec["fixes"].append(d["verified_fix"])

            if rec["occurrences"] >= threshold:
                existing_ids = {g["id"] for g in self.data.get("generalized_rules", [])}
                rule_id = f"PROMOTED_{code}"
                if rule_id not in existing_ids:
                    rule = {
                        "id": rule_id,
                        "source_code": code,
                        "occurrences": rec["occurrences"],
                        "projects": list(rec["projects"]),
                        "guidance": rec["fixes"][0] if rec["fixes"] else d["verified_fix"],
                        "promoted_at": now,
                    }
                    self.data.setdefault("generalized_rules", []).append(rule)
                    promoted.append(rule)
                else:
                    for g in self.data["generalized_rules"]:
                        if g["id"] == rule_id:
                            g["occurrences"] = rec["occurrences"]
                            g["projects"] = list(rec["projects"])

        self.save()
        return {
            "ok": True,
            "recorded_count": len(diags),
            "fixed": fixed,
            "promoted_rules": promoted,
            "total_generalized_rules": len(self.data.get("generalized_rules", [])),
            "protocol_path": str(self.path),
        }

    def validate_proactive(self, project_dir: Path) -> dict[str, Any]:
        """Run all proactive protocol checks on a project directory."""
        errors: list[str] = []
        warnings: list[str] = []
        checks: list[dict[str, Any]] = []

        # 1. Core CLI validator (manifest + Lua/JS syntax + API surface + asset refs)
        val = genesis_cli.validate_project(project_dir)
        cli_errs = val.get("errors", [])
        cli_warns = val.get("warnings", [])
        missing_asset_warns = [w for w in cli_warns if "[SCRIPT_ASSET_MISSING]" in w]
        other_warns = [w for w in cli_warns if "[SCRIPT_ASSET_MISSING]" not in w]
        errors.extend(cli_errs)
        errors.extend(missing_asset_warns)
        warnings.extend(other_warns)
        checks.append({
            "id": "SCRIPT_SYNTAX_AND_API_VALID",
            "ok": len(cli_errs) == 0,
            "details": cli_errs[:5],
        })
        checks.append({
            "id": "ASSET_REFERENCE_CONSISTENCY",
            "ok": len(missing_asset_warns) == 0,
            "details": missing_asset_warns[:5],
        })

        # 2. Scan scripts for proactive protocol patterns
        scripts_dir = project_dir / "scripts"
        lua_files = sorted(scripts_dir.rglob("*.lua")) if scripts_dir.is_dir() else []
        js_files = sorted(scripts_dir.rglob("*.js")) if scripts_dir.is_dir() else []
        all_scripts = lua_files + js_files

        has_playtest_hook = False
        sandbox_violations: list[str] = []
        tick_cb_leaks: list[str] = []
        ui_begin_issues: list[str] = []
        dt_clamp_found = False

        banned_lua = re.compile(r"\b(os\.execute|io\.popen|io\.open|loadfile|dofile)\s*\(")
        req_traversal = re.compile(r"""\brequire\s*\(\s*["'][^"']*\.\.[^"']*["']""")
        tick_header_lua = re.compile(r"^\s*function\s+tick\s*\(", re.MULTILINE)
        tick_header_js = re.compile(r"^\s*function\s+tick\s*\(", re.MULTILINE)

        for sf in all_scripts:
            text = sf.read_text(encoding="utf-8", errors="ignore")
            rel = sf.relative_to(project_dir).as_posix()
            if "__GENESIS_PLAYTEST__" in text:
                has_playtest_hook = True
            if banned_lua.search(text) or req_traversal.search(text):
                sandbox_violations.append(f"{rel}: disallowed sandbox call or '..' require traversal")
            if "math.min" in text or "clamp" in text or "Math.min" in text:
                dt_clamp_found = True

            # Check CommandBuffer.new / addCommandBuffer inside tick() body
            m = tick_header_lua.search(text) or tick_header_js.search(text)
            if m:
                after_tick = text[m.start():]
                if re.search(r"\bCommandBuffer\.new\s*\(", after_tick) or re.search(r"addCommandBuffer\s*\(", after_tick):
                    tick_cb_leaks.append(
                        f"{rel}: CommandBuffer.new / addCommandBuffer appears after tick() header (allocate in start() instead)"
                    )

            # Check game_ui widgets without game_ui:begin()
            uses_ui_widget = bool(re.search(r"\bgame_ui[:.](panel|label|button|progressBar|image|spriteFrame)\s*\(", text))
            if uses_ui_widget and not re.search(r"\bgame_ui[:.]begin\s*\(", text):
                # Only warn if this is the main script (helper modules may assume main calls begin())
                if sf.name in ("main.lua", "main.js"):
                    ui_begin_issues.append(f"{rel}: uses game_ui widgets without calling game_ui:begin()")

        checks.append({"id": "PLAYTEST_HOOK_PRESENT", "ok": has_playtest_hook, "details": [] if has_playtest_hook else ["Missing __GENESIS_PLAYTEST__ hook"]})
        if not has_playtest_hook:
            warnings.append("No __GENESIS_PLAYTEST__ hook found; playtest inspection will rely on ECS/UI fallback.")

        checks.append({"id": "SANDBOX_REQUIRE_SAFETY", "ok": len(sandbox_violations) == 0, "details": sandbox_violations})
        errors.extend(sandbox_violations)

        checks.append({"id": "NO_UNBOUNDED_CB_IN_TICK", "ok": len(tick_cb_leaks) == 0, "details": tick_cb_leaks})
        errors.extend(tick_cb_leaks)

        checks.append({"id": "GAME_UI_SINGLE_BEGIN", "ok": len(ui_begin_issues) == 0, "details": ui_begin_issues})
        warnings.extend(ui_begin_issues)

        checks.append({"id": "DT_CLAMP_HYGIENE", "ok": dt_clamp_found, "details": [] if dt_clamp_found else ["Consider clamping dt in tick()"]})
        if not dt_clamp_found:
            warnings.append("No explicit dt clamping detected in scripts.")

        return {
            "ok": len(errors) == 0,
            "errors": errors,
            "warnings": warnings,
            "checks": checks,
            "diagnostics": self.diagnose(errors) if errors else [],
            "generalized_rules_active": len(self.data.get("generalized_rules", [])),
        }


# ---------------------------------------------------------------------------
# Playtest IPC Driver & Image Metrics
# ---------------------------------------------------------------------------

class _PlaytestSession:
    def __init__(self, player_bin: Path, backend: str):
        self.proc = subprocess.Popen(
            [str(player_bin), "--playtest-ipc", "--backend", backend],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            # The IPC loop consumes stdout only. Player logs must never fill a
            # second pipe while four backends exercise the generated scripts.
            stderr=subprocess.DEVNULL,
            text=True,
            bufsize=1,
        )
        self._seq = 0

    def call(self, op: str, **kwargs: Any) -> dict[str, Any]:
        self._seq += 1
        req = {"id": self._seq, "op": op, **kwargs}
        assert self.proc.stdin and self.proc.stdout
        self.proc.stdin.write(json.dumps(req) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"genesis_player IPC EOF on op={op}")
        return json.loads(line)

    def close(self) -> None:
        with self.proc:
            try:
                if self.proc.poll() is None:
                    self.call("close")
                    self.proc.wait(timeout=3)
            except Exception:
                self.proc.kill()


def _image_metrics(path: Path) -> dict[str, float]:
    arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)
    lum = (0.2126 * arr[:, :, 0] + 0.7152 * arr[:, :, 1] + 0.0722 * arr[:, :, 2]) / 255.0
    return {
        "width": int(arr.shape[1]),
        "height": int(arr.shape[0]),
        "mean_luma": float(lum.mean()),
        "std_luma": float(lum.std()),
        "non_black_ratio": float((lum > 0.015).mean()),
    }


def _image_diff(path_a: Path, path_b: Path) -> dict[str, float]:
    a = np.asarray(Image.open(path_a).convert("RGB"), dtype=np.int16)
    b = np.asarray(Image.open(path_b).convert("RGB"), dtype=np.int16)
    if a.shape != b.shape:
        return {"mean_diff_255": 255.0, "worst_255": 255.0}
    d = np.abs(a - b)
    return {
        "mean_diff_255": float(d.mean()),
        "worst_255": float(d.max()),
    }


def _find_start_button(widgets: list[dict[str, Any]]) -> str | None:
    keywords = ("start", "play", "begin", "go", "run", "adventure", "duel", "retry")
    buttons = [w for w in widgets if w.get("kind") == "button"]
    for kw in keywords:
        for b in buttons:
            bid = str(b.get("id", "")).lower()
            lbl = str(b.get("label", "")).lower()
            if kw in bid or kw in lbl:
                return b.get("id") or b.get("label")
    if buttons:
        return buttons[0].get("id") or buttons[0].get("label")
    return None


def _find_action_button(widgets: list[dict[str, Any]], exclude: str | None) -> str | None:
    buttons = [w for w in widgets if w.get("kind") == "button"]
    for b in buttons:
        ident = b.get("id") or b.get("label")
        if ident and ident != exclude:
            return ident
    return None


# ---------------------------------------------------------------------------
# 6-Dimension Automated Playability Evaluator
# ---------------------------------------------------------------------------

def evaluate_project(
    target: Path,
    backends: list[str] | None = None,
    width: int = 640,
    height: int = 360,
    seed: int = 42,
    protocol: DebugProtocol | None = None,
    record_to_protocol: bool = False,
) -> dict[str, Any]:
    """Run 6-dimension Genesis-Bench automated playability evaluation on a project dir or .gpkg."""
    target = target.resolve()
    is_gpkg = target.is_file() and target.suffix.lower() == ".gpkg"
    project_dir = None if is_gpkg else (target.parent if target.is_file() else target)
    project_name = target.stem if is_gpkg else (project_dir.name if project_dir else target.name)

    proto = protocol or DebugProtocol()
    player_bin = genesis_cli.find_player_binary()
    if not player_bin:
        return {"ok": False, "error": "genesis_player binary not found; build GenesisPlayer first"}

    backends = backends or ["metal"]
    primary_backend = backends[0]
    all_errors: list[str] = []
    dimensions: dict[str, dict[str, Any]] = {}

    # --- Dimension 1: Static & Contract Gate (15 pts) ---
    if project_dir is not None:
        pro = proto.validate_proactive(project_dir)
        s1_score = 15 if pro["ok"] else max(0, 15 - 5 * len(pro["errors"]))
        if not any(c["id"] == "PLAYTEST_HOOK_PRESENT" and c["ok"] for c in pro["checks"]):
            s1_score = max(0, s1_score - 3)
        all_errors.extend(pro["errors"])
        dimensions["static_contract"] = {
            "score": s1_score,
            "max": 15,
            "passed": pro["ok"],
            "errors": pro["errors"],
            "warnings": pro["warnings"],
        }
    else:
        # .gpkg validation via genesis_pack.py
        vproc = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools" / "genesis_pack.py"), "validate", str(target)],
            capture_output=True, text=True,
        )
        gpkg_ok = vproc.returncode == 0
        if not gpkg_ok:
            all_errors.append(f"gpkg validation failed: {vproc.stderr or vproc.stdout}")
        dimensions["static_contract"] = {
            "score": 15 if gpkg_ok else 0,
            "max": 15,
            "passed": gpkg_ok,
            "errors": [] if gpkg_ok else [vproc.stderr.strip() or vproc.stdout.strip()],
            "warnings": [],
        }

    open_kwargs: dict[str, Any] = {
        "width": width,
        "height": height,
        "headless": True,
        "fixed_dt": 1.0 / 60.0,
        "seed": seed,
    }
    if is_gpkg:
        open_kwargs["package"] = str(target)
    else:
        open_kwargs["project"] = str(project_dir)

    with tempfile.TemporaryDirectory(prefix="genesis_bench_") as tmp:
        tmp_dir = Path(tmp)
        session = _PlaytestSession(player_bin, primary_backend)
        try:
            # --- Dimension 2: Boot & Zero-Error Stability (20 pts) ---
            r_open = session.call("open", **open_kwargs)
            if not r_open.get("ok"):
                err = f"boot failed: {r_open.get('error', 'unknown')}"
                all_errors.append(err)
                dimensions["boot_stability"] = {"score": 0, "max": 20, "passed": False, "error": err}
                return _finalize_bench(project_name, primary_backend, backends, dimensions, all_errors, proto, record_to_protocol)

            # Run 15 warmup frames
            session.call("act", actions=[{"type": "wait", "frames": 15}])
            insp0 = session.call("inspect")
            boot_errs = insp0.get("script_errors", [])
            all_errors.extend(boot_errs)
            boot_ok = len(boot_errs) == 0
            dimensions["boot_stability"] = {
                "score": 20 if boot_ok else 0,
                "max": 20,
                "passed": boot_ok,
                "frame": insp0.get("frame", 0),
                "entity_count": insp0.get("entity_count", 0),
                "script_errors": boot_errs,
            }

            # --- Dimension 3: Visual Non-Blank & Contrast Richness (20 pts) ---
            cap0_path = tmp_dir / f"boot_{primary_backend}.png"
            cap0 = session.call("capture", path=str(cap0_path))
            m0 = _image_metrics(cap0_path) if cap0.get("ok") and cap0_path.is_file() else {
                "mean_luma": 0.0, "std_luma": 0.0, "non_black_ratio": 0.0
            }
            is_blank = bool(cap0.get("is_blank", True)) or m0["std_luma"] < 0.008
            if is_blank:
                all_errors.append(f"blank frame detected at boot (mean_luma={m0['mean_luma']:.4f}, std={m0['std_luma']:.4f})")
            v_score = 0
            if not is_blank:
                v_score += 12
                if m0["std_luma"] >= 0.04:
                    v_score += 4
                if m0["non_black_ratio"] >= 0.15:
                    v_score += 4
            dimensions["visual_richness"] = {
                "score": v_score,
                "max": 20,
                "passed": not is_blank,
                "is_blank": is_blank,
                **m0,
            }

            # --- Dimension 4: Interactive Input & State/Visual Delta (20 pts) ---
            snap_before = copy.deepcopy(insp0.get("snapshot"))
            widgets0 = insp0.get("ui_widgets", [])
            start_btn = _find_start_button(widgets0)
            act_seq: list[dict[str, Any]] = []
            if start_btn:
                act_seq.append({"type": "click_button", "id": start_btn})
                act_seq.append({"type": "wait", "frames": 6})
            else:
                act_seq.append({"type": "press", "key": "space", "frames": 3})
                act_seq.append({"type": "wait", "frames": 6})
            session.call("act", actions=act_seq)

            insp_mid = session.call("inspect")
            action_btn = _find_action_button(insp_mid.get("ui_widgets", []), start_btn)
            play_seq: list[dict[str, Any]] = []
            if action_btn:
                play_seq.append({"type": "click_button", "id": action_btn})
                play_seq.append({"type": "wait", "frames": 8})
            # Also exercise movement & action keys (works for arcade/platformer/3D)
            play_seq.extend([
                {"type": "key_down", "key": "d"},
                {"type": "wait", "frames": 24},
                {"type": "press", "key": "space", "frames": 3},
                {"type": "wait", "frames": 14},
                {"type": "key_up", "key": "d"},
                {"type": "wait", "frames": 6},
            ])
            session.call("act", actions=play_seq)
            insp1 = session.call("inspect")
            snap_after = insp1.get("snapshot")
            play_errs = insp1.get("script_errors", [])
            all_errors.extend([e for e in play_errs if e not in all_errors])

            cap1_path = tmp_dir / f"after_input_{primary_backend}.png"
            session.call("capture", path=str(cap1_path))
            vis_delta = _image_diff(cap0_path, cap1_path) if (cap0_path.is_file() and cap1_path.is_file()) else {"mean_diff_255": 0.0, "worst_255": 0.0}
            state_changed = (snap_before != snap_after) and (snap_after is not None)
            visual_changed = vis_delta["mean_diff_255"] > 0.2
            if not state_changed and not visual_changed:
                all_errors.append("no state change after input (zero input delta)")
            i_score = 0
            if state_changed:
                i_score += 10
            if visual_changed:
                i_score += 10
            if play_errs:
                i_score = max(0, i_score - 10)
            dimensions["input_responsiveness"] = {
                "score": i_score,
                "max": 20,
                "passed": (state_changed or visual_changed) and len(play_errs) == 0,
                "state_changed": state_changed,
                "visual_changed": visual_changed,
                "visual_delta_mean_255": round(vis_delta["mean_diff_255"], 3),
                "start_button_clicked": start_btn,
                "action_button_clicked": action_btn,
                "snapshot_before": snap_before,
                "snapshot_after": snap_after,
            }

            # --- Dimension 5: Determinism & Reset Hygiene (10 pts) ---
            r_reset1 = session.call("reset", seed=seed)
            session.call("act", actions=[{"type": "wait", "frames": 10}])
            insp_r1 = session.call("inspect")
            cap_r1 = tmp_dir / f"reset1_{primary_backend}.png"
            session.call("capture", path=str(cap_r1))

            r_reset2 = session.call("reset", seed=seed)
            session.call("act", actions=[{"type": "wait", "frames": 10}])
            insp_r2 = session.call("inspect")
            cap_r2 = tmp_dir / f"reset2_{primary_backend}.png"
            session.call("capture", path=str(cap_r2))

            reset_ok = bool(r_reset1.get("ok")) and bool(r_reset2.get("ok")) and len(insp_r2.get("script_errors", [])) == 0
            det_snap_match = insp_r1.get("snapshot") == insp_r2.get("snapshot")
            det_img = _image_diff(cap_r1, cap_r2) if (cap_r1.is_file() and cap_r2.is_file()) else {"mean_diff_255": 255.0}
            det_pix_match = det_img["mean_diff_255"] <= 0.1
            d_score = (5 if reset_ok else 0) + (3 if det_snap_match else 0) + (2 if det_pix_match else 0)
            dimensions["determinism_reset"] = {
                "score": d_score,
                "max": 10,
                "passed": reset_ok and det_snap_match and det_pix_match,
                "reset_ok": reset_ok,
                "snapshot_reproducible": det_snap_match,
                "pixel_reproducible": det_pix_match,
                "repeat_diff_255": round(det_img["mean_diff_255"], 4),
            }
        finally:
            session.close()

        # --- Dimension 6: Cross-Backend Rendering Parity (15 pts) ---
        if len(backends) <= 1:
            dimensions["backend_parity"] = {
                "score": 15 if dimensions["visual_richness"]["passed"] else 0,
                "max": 15,
                "passed": dimensions["visual_richness"]["passed"],
                "mode": "single_backend",
                "backends": backends,
                "pairs": [],
            }
        else:
            backend_caps: dict[str, Path] = {}
            parity_errors: list[str] = []
            for be in backends:
                s_be = _PlaytestSession(player_bin, be)
                try:
                    ro = s_be.call("open", **open_kwargs)
                    if not ro.get("ok"):
                        parity_errors.append(f"backend parity open failed on {be}: {ro.get('error')}")
                        continue
                    s_be.call("act", actions=[{"type": "wait", "frames": 10}])
                    p_out = tmp_dir / f"parity_{be}.png"
                    rc = s_be.call("capture", path=str(p_out))
                    if rc.get("ok") and p_out.is_file():
                        backend_caps[be] = p_out
                    else:
                        parity_errors.append(f"backend parity capture failed on {be}")
                finally:
                    s_be.close()

            pairs: list[dict[str, Any]] = []
            worst_mean = 0.0
            be_keys = list(backend_caps.keys())
            for i in range(len(be_keys)):
                for j in range(i + 1, len(be_keys)):
                    a, b = be_keys[i], be_keys[j]
                    dm = _image_diff(backend_caps[a], backend_caps[b])
                    worst_mean = max(worst_mean, dm["mean_diff_255"])
                    pair_ok = dm["mean_diff_255"] <= 1.0
                    if not pair_ok:
                        parity_errors.append(
                            f"backend parity drift {a} vs {b}: mean_diff={dm['mean_diff_255']:.3f}/255"
                        )
                    pairs.append({
                        "a": a,
                        "b": b,
                        "mean_diff_255": round(dm["mean_diff_255"], 4),
                        "worst_255": round(dm["worst_255"], 1),
                        "passed": pair_ok,
                    })
            all_errors.extend(parity_errors)
            parity_ok = len(parity_errors) == 0 and len(backend_caps) == len(backends)
            p_score = 15 if parity_ok else max(0, 15 - 5 * len(parity_errors))
            dimensions["backend_parity"] = {
                "score": p_score,
                "max": 15,
                "passed": parity_ok,
                "mode": "multi_backend",
                "backends": backends,
                "worst_mean_diff_255": round(worst_mean, 4),
                "pairs": pairs,
            }

    return _finalize_bench(project_name, primary_backend, backends, dimensions, all_errors, proto, record_to_protocol)


def _finalize_bench(
    project_name: str,
    primary_backend: str,
    backends: list[str],
    dimensions: dict[str, dict[str, Any]],
    errors: list[str],
    proto: DebugProtocol,
    record_to_protocol: bool,
) -> dict[str, Any]:
    total = sum(int(d.get("score", 0)) for d in dimensions.values())
    max_total = sum(int(d.get("max", 0)) for d in dimensions.values())
    grade = "S" if total >= 95 else ("A" if total >= 85 else ("B" if total >= 70 else ("C" if total >= 50 else "F")))
    hard_pass = (
        dimensions.get("boot_stability", {}).get("passed", False)
        and dimensions.get("visual_richness", {}).get("passed", False)
        and dimensions.get("input_responsiveness", {}).get("passed", False)
        and total >= 75
    )
    diagnostics = proto.diagnose(errors) if errors else []
    recorded = None
    if record_to_protocol and errors:
        recorded = proto.record_session(project_name, errors, fixed=False)

    return {
        "ok": hard_pass,
        "project": project_name,
        "primary_backend": primary_backend,
        "backends": backends,
        "score": total,
        "max_score": max_total,
        "grade": grade,
        "dimensions": dimensions,
        "errors": errors,
        "diagnostics": diagnostics,
        "protocol_recording": recorded,
    }


def render_suite_markdown(results: list[dict[str, Any]]) -> str:
    lines = [
        "# Genesis-Bench Playability Report",
        "",
        "| Project | Backends | Score | Grade | Static | Boot | Visual | Input | Determinism | Parity | Status |",
        "| --- | --- | ---: | :---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |",
    ]
    for r in results:
        d = r.get("dimensions", {})
        lines.append(
            f"| `{r['project']}` | `{','.join(r['backends'])}` | **{r['score']}/{r['max_score']}** | **{r['grade']}** "
            f"| {d.get('static_contract', {}).get('score', 0)}/15 "
            f"| {d.get('boot_stability', {}).get('score', 0)}/20 "
            f"| {d.get('visual_richness', {}).get('score', 0)}/20 "
            f"| {d.get('input_responsiveness', {}).get('score', 0)}/20 "
            f"| {d.get('determinism_reset', {}).get('score', 0)}/10 "
            f"| {d.get('backend_parity', {}).get('score', 0)}/15 "
            f"| {'PASS' if r['ok'] else 'FAIL'} |"
        )
    avg = sum(r["score"] for r in results) / max(1, len(results))
    lines.extend(["", f"Average Playability Score: **{avg:.1f}/100** ({sum(1 for r in results if r['ok'])}/{len(results)} PASS)"])
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Genesis-Bench automated playability evaluator & self-evolving Debug Protocol")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_eval = sub.add_parser("eval", help="Evaluate one Genesis game project or .gpkg")
    p_eval.add_argument("target", help="Project directory, genesis.project.json, or .gpkg file")
    p_eval.add_argument("--backends", default="metal", help="Comma-separated backends (e.g. gl,vulkan,metal,webgpu)")
    p_eval.add_argument("--all-backends", action="store_true", help="Evaluate cross-backend parity across gl,vulkan,metal,webgpu")
    p_eval.add_argument("--width", type=int, default=640)
    p_eval.add_argument("--height", type=int, default=360)
    p_eval.add_argument("--seed", type=int, default=42)
    p_eval.add_argument("--record-errors", action="store_true", help="Record observed failures to persistent Debug Protocol")
    p_eval.add_argument("--out", default="", help="Optional JSON report output path")

    p_suite = sub.add_parser("suite", help="Run Genesis-Bench across multiple projects or .gpkg packages")
    p_suite.add_argument("targets", nargs="+", help="One or more project directories or .gpkg paths")
    p_suite.add_argument("--backends", default="metal")
    p_suite.add_argument("--all-backends", action="store_true")
    p_suite.add_argument("--out-dir", default="", help="Optional directory to write bench_report.json & bench_report.md")

    p_proto = sub.add_parser("protocol", help="Inspect, run proactive checks, diagnose, record, or reset Debug Protocol")
    p_proto.add_argument("action", choices=["inspect", "proactive", "diagnose", "record", "reset"])
    p_proto.add_argument("--project", default="")
    p_proto.add_argument("--errors", nargs="*", default=[])
    p_proto.add_argument("--fix-note", default="")
    p_proto.add_argument("--protocol-file", default="")

    args = parser.parse_args(argv)

    if args.cmd == "eval":
        backends = ["gl", "vulkan", "metal", "webgpu"] if args.all_backends else [b.strip() for b in args.backends.split(",") if b.strip()]
        res = evaluate_project(
            Path(args.target),
            backends=backends,
            width=args.width,
            height=args.height,
            seed=args.seed,
            record_to_protocol=args.record_errors,
        )
        if args.out:
            out_p = Path(args.out)
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(json.dumps(res, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        print(json.dumps(res, indent=2, ensure_ascii=False))
        return 0 if res.get("ok") else 1

    if args.cmd == "suite":
        backends = ["gl", "vulkan", "metal", "webgpu"] if args.all_backends else [b.strip() for b in args.backends.split(",") if b.strip()]
        results = [evaluate_project(Path(t), backends=backends) for t in args.targets]
        md = render_suite_markdown(results)
        summary = {
            "ok": all(r.get("ok") for r in results),
            "count": len(results),
            "passed": sum(1 for r in results if r.get("ok")),
            "average_score": round(sum(r.get("score", 0) for r in results) / max(1, len(results)), 2),
            "results": results,
        }
        if args.out_dir:
            od = Path(args.out_dir)
            od.mkdir(parents=True, exist_ok=True)
            (od / "bench_report.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            (od / "bench_report.md").write_text(md, encoding="utf-8")
        print(md)
        return 0 if summary["ok"] else 1

    if args.cmd == "protocol":
        proto = DebugProtocol(Path(args.protocol_file) if args.protocol_file else None)
        if args.action == "inspect":
            print(json.dumps(proto.data, indent=2, ensure_ascii=False))
            return 0
        if args.action == "reset":
            print(json.dumps(proto.reset_to_seed(), indent=2, ensure_ascii=False))
            return 0
        if args.action == "proactive":
            if not args.project:
                raise SystemExit("--project is required for proactive check")
            res = proto.validate_proactive(Path(args.project).resolve())
            print(json.dumps(res, indent=2, ensure_ascii=False))
            return 0 if res["ok"] else 1
        if args.action == "diagnose":
            print(json.dumps({"diagnostics": proto.diagnose(args.errors)}, indent=2, ensure_ascii=False))
            return 0
        if args.action == "record":
            res = proto.record_session(args.project or "unnamed", args.errors, fixed=True, fix_note=args.fix_note)
            print(json.dumps(res, indent=2, ensure_ascii=False))
            return 0

    return 1


if __name__ == "__main__":
    sys.exit(main())
