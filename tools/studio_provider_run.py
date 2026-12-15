"""Track one Studio CLI invocation. Never replay a generation command on failure."""

import contextvars
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time


IMAGE_SECONDS = 600
MODEL_SECONDS = 900
RIGGED_SECONDS = 1650
LOOKUP_SECONDS = 240
_current = contextvars.ContextVar("studio_asset_attempt", default=None)
_BRIDGE = Path(__file__).with_name("studio_aistudio.py").resolve()
_STAGES = {"image": "Image", "model": "Model", "rig": "Rigging"}
_RESULT_ERRORS = {
    "resolving": "Generation completed, but the provider did not return a usable download link.",
    "downloading": "Generation completed, but the result could not be downloaded or staged.",
}


def time_limit(item):
    if item["kind"] != "model":
        return IMAGE_SECONDS
    return RIGGED_SECONDS if item.get("rig") else MODEL_SECONDS


def _route(cmd):
    return hashlib.sha256(json.dumps(cmd, ensure_ascii=True).encode()).hexdigest()


def _supported(cmd):
    # Use the adapter's own interpreter and dependencies. Never import it into
    # the worker or change the user's installation, settings or environment.
    return (len(cmd) == 2 and re.fullmatch(r"python(?:3(?:\.\d+)?)?", Path(cmd[0]).name)
            and Path(cmd[1]).is_absolute() and Path(cmd[1]).name == "aistudio_provider.py")


def _receipt(event):
    if not isinstance(event, dict) or event.get("stage") not in tuple(_STAGES):
        return {}
    ident = event.get("task_id")
    if (type(ident) not in (int, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,95}", str(ident))
            or str(ident).lower().startswith(("sk-", "token-", "bearer-"))):
        return {}
    if not all(type(event.get(k)) is int and event[k] > 0 for k in ("project_id", "asset_id")):
        return {}
    return {k: event[k] for k in ("stage", "task_id", "project_id", "asset_id")}


class Attempt:
    def __init__(self, name, report):
        self.name = name
        self.report = report
        self.receipt = {}
        self.result_error = ""
        self.source_png = None

    def __enter__(self):
        self.token = _current.set(self)
        return self

    def __exit__(self, *_):
        _current.reset(self.token)

    def _progress(self, path, route, elapsed, note):
        try:
            event = json.loads(path.read_text(encoding="utf-8"))
            ticket = _receipt(event)
        except (OSError, ValueError):
            ticket = {}
        if ticket:
            self.receipt = dict(ticket, route=route, path=self.name)
            note = f"{_STAGES[ticket['stage']]} task {ticket['task_id']}"
            value = event.get("progress")
            if type(value) is int and 0 <= value <= 100:
                note += f" / {value}%"
            phase = event.get("phase")
            self.result_error = _RESULT_ERRORS.get(phase, "") if isinstance(phase, str) else ""
            if self.result_error:
                note += " / " + ("resolving output" if phase == "resolving" else "downloading")
        self.report(f"{self.name} / {note} / elapsed {int(elapsed)}s")

    def run(self, cmd, args, timeout, *, original=None):
        started = time.monotonic()
        route = _route(cmd)
        with tempfile.TemporaryDirectory(prefix="studio-status-") as temp:
            state = Path(temp) / "task.json"
            if original:
                state.write_text(json.dumps(original), encoding="utf-8")
            argv = cmd + args
            if _supported(cmd):
                argv = [cmd[0], "-B", "-u", str(_BRIDGE), cmd[1], str(state), *args]
            elif original:
                raise ValueError("This CLI cannot check the saved task.")
            # Never forward arbitrary stderr, URLs, commands or CLI metadata.
            note = "checking original task" if original else "waiting for provider"
            with subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE) as proc:
                try:
                    while True:
                        elapsed = time.monotonic() - started
                        self._progress(state, route, elapsed, note)
                        if elapsed >= timeout:
                            raise subprocess.TimeoutExpired("asset CLI", timeout)
                        try:
                            out, err = proc.communicate(timeout=min(5, timeout - elapsed))
                            break
                        except subprocess.TimeoutExpired as pending:
                            # Legacy CLIs may report a percentage but no task ID.
                            matches = re.findall(rb"(?m)^\[progress\] (\d{1,3})\b", (pending.stderr or b"")[-2048:])
                            if matches and int(matches[-1]) <= 100:
                                note = f"provider {int(matches[-1])}%"
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.communicate()
                    self._progress(state, route, time.monotonic() - started, note)
            if not proc.returncode:
                self.result_error = ""
            return subprocess.CompletedProcess("asset CLI", proc.returncode,
                                               out.decode("utf-8", "replace"), err.decode("utf-8", "replace"))


def track(name, report):
    return Attempt(name, report)


def run_cli(cmd, args, timeout):
    attempt = _current.get()
    if attempt is None and args[:1] == ["gen-image"] and _supported(cmd):
        # Standalone Asset Hub images need the same output resolver as Studio.
        attempt = Attempt("image", lambda _: None)
    if attempt is not None:
        return attempt.run(cmd, args, timeout)
    return subprocess.run(cmd + args, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=timeout)


def remember_image(path):
    """Keep the verified, size-limited PNG until Studio accepts the processed asset."""
    attempt = _current.get()
    if attempt is not None:
        attempt.source_png = path.read_bytes()


def finished():
    """Model jobs do not have a local image repacking step."""
    attempt = _current.get()
    if attempt is not None:
        attempt.receipt = {}


def lookup(original, item, output, report):
    """A distinct command with no prompt, generation options or billing permission."""
    import genesis_asset_hub as hub

    ticket = _receipt(original)
    kind = "3d" if item["kind"] == "model" else "image"
    cfg = hub._load_external_provider_cfg(kind)
    cmd = cfg["cmd"] if cfg else []
    if (not ticket or original.get("path") != item["path"] or not _supported(cmd)
            or _route(cmd) != original.get("route")
            or (kind == "image") != (ticket["stage"] == "image")
            or (ticket["stage"] == "rig" and not item.get("rig"))):
        raise ValueError("Restore the original provider and task settings to check this job.")
    label = f"Task {ticket['task_id']}"
    attempt = Attempt(item["path"], report)
    try:
        proc = attempt.run(cmd, ["recover", str(output)], LOOKUP_SECONDS, original=ticket)
        result = json.loads(proc.stdout) if not proc.returncode else {}
    except (OSError, ValueError, subprocess.SubprocessError):
        result = {}
    status = result.get("status") if isinstance(result, dict) else None
    if status in ("failed", "oversized"):
        reason = "failed on the provider" if status == "failed" else "exceeded the asset size limit"
        report(f"{label} {reason}. A replacement needs new approval.")
        return False
    if status == "pending":
        raise ValueError(f"{label} is still running. Check again later.")
    if status != "complete":
        if attempt.result_error:
            raise ValueError(f"{label}: {attempt.result_error} Check the original task again.")
        raise ValueError(f"Could not confirm {label} or download its result. Check provider status and retry lookup.")
    if item.get("rig") and ticket["stage"] != "rig":
        report(f"{label} completed without a recorded rig. A new model and rig require approval.")
        return False
    return True
