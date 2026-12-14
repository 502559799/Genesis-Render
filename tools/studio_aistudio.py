"""Child-process adapter for the Python AI Studio CLI, including read-only recovery.

The installed CLI has no task-status subcommand and returns IDs only on success.
Observe its decoded task replies inside this one invocation, without changing
the installed script. The CLI still owns submission, authentication and pricing.
"""

from contextlib import suppress
import importlib.util
import json
from pathlib import Path
import sys
import urllib.request


def _write(path, event):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(event), encoding="utf-8")
    tmp.replace(path)


def observe(adapter, state, kind):
    """Record a receipt immediately after create, before the first polling call."""
    submit = adapter._submit_and_poll
    unwrap = adapter._unwrap

    def tracked(project_id, capability_kind, *args, **kwargs):
        stage = "rig" if capability_kind.endswith(".rigging") else kind
        event = {}

        def record(decoded):
            task = decoded.get("Task") if isinstance(decoded, dict) else None
            if not isinstance(task, dict):
                return
            if not event:
                task_id = task.get("TaskID")
                asset = decoded.get("ResourceID") or task.get("BillingResourceID")
                if not task_id or not asset:
                    return
                event.update(stage=stage, project_id=int(project_id), task_id=task_id, asset_id=int(asset))
            if str(task.get("Progress", "")).isdigit():
                event["progress"] = int(task["Progress"])
            _write(state, event)

        def watch(response):
            decoded = unwrap(response)
            # Observation must never turn a successful creation into a CLI retry.
            with suppress(OSError, ValueError, TypeError, OverflowError):
                record(decoded)
            return decoded

        # Only observe the CLI's normal submit/poll routine, not preprocessing,
        # authentication, quota calls or a separate rig eligibility check.
        adapter._unwrap = watch
        try:
            result = submit(project_id, capability_kind, *args, **kwargs)
            if event:
                with suppress(OSError, ValueError, TypeError):
                    _write(state, dict(event, downloading=True))
            return result
        finally:
            adapter._unwrap = unwrap

    adapter._submit_and_poll = tracked


def recover(adapter, state, output):
    """One status check and, only on success, download the same resource."""
    ticket = json.loads(state.read_text(encoding="utf-8"))
    task_id, resource = ticket["task_id"], int(ticket["asset_id"])
    reply = adapter._http_json("/api/v1/cli/tasks/get", {
        "project_id": int(ticket["project_id"]), "request_json": json.dumps({"TaskID": task_id}),
    }, token=adapter.get_access_token(), timeout=30)
    decoded = adapter._unwrap(reply)
    task = decoded["Task"]
    if (str(task.get("TaskID", task_id)) != str(task_id)
            or int(decoded.get("ResourceID") or resource) != resource
            or int(task.get("BillingResourceID") or resource) != resource):
        raise ValueError("Mismatched task")
    status = int(task["Status"])
    if status < 4:
        _write(state, dict(ticket, progress=int(task.get("Progress") or 0)))
        return "pending"
    if status > 4:
        return "failed"
    _write(state, dict(ticket, downloading=True))
    detail = adapter._http_json("/api/v1/cli/assets/detail", {"asset_id": resource},
                                token=adapter.get_access_token(), timeout=30)
    asset = detail["asset"]
    image = ticket["stage"] == "image"
    artifacts = [a for a in asset.get("artifacts", []) if a.get("status") == "success" and a.get("url")]
    if not image:
        artifacts.sort(key=lambda a: a.get("format") != "glb")
    url = artifacts[0]["url"] if artifacts else asset.get("preview_url") if image else None
    if not isinstance(url, str) or not url.startswith("https://"):
        raise ValueError("Artifact not yet available")
    limit = (8 if image else 64) * 1024 * 1024
    with urllib.request.urlopen(url, timeout=120) as response, output.open("xb") as dest:
        while chunk := response.read(65536):
            limit -= len(chunk)
            if limit < 0:
                return "oversized"
            dest.write(chunk)
    if ticket["stage"] == "rig":
        adapter.inject_humanoid_animations(output, output)
    return "complete"


def main(script, state, action, *args):
    spec = importlib.util.spec_from_file_location("aistudio_provider", script)
    adapter = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = adapter
    spec.loader.exec_module(adapter)
    if action == "recover":
        result = recover(adapter, Path(state), Path(args[0]))
        print(json.dumps({"status": result}))
        return 0
    if action not in ("gen-image", "gen-3d"):
        raise ValueError("Unsupported asset action")
    observe(adapter, Path(state), "image" if action == "gen-image" else "model")
    return adapter.main([action, *args])


if __name__ == "__main__":
    try:
        raise SystemExit(main(*sys.argv[1:]))
    except Exception as exc:
        # The parent classifies this diagnostic privately. A full traceback can
        # misleadingly contain "timeout=..." even when e.g. auth failed.
        raise SystemExit(str(exc)) from None
