"""Child-process adapter for the Python AI Studio CLI, including read-only recovery.

The installed CLI has no task-status subcommand and returns IDs only on success.
Observe its decoded task replies inside this one invocation, without changing
the installed script. The CLI still owns submission, authentication and pricing.
"""

from contextlib import suppress
import importlib.util
import json
from pathlib import Path
import re
import sys
import urllib.request


_DETAIL = "/api/v1/cli/assets/detail"
_DOWNLOAD = "/api/v1/cli/assets/download"


def _write(path, event):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(event), encoding="utf-8")
    tmp.replace(path)


def _checked_task(decoded, ticket):
    task = decoded["Task"]
    resource = ticket["asset_id"]
    if (str(task.get("TaskID")) != str(ticket["task_id"])
            or int(decoded.get("ResourceID") or resource) != resource
            or int(task.get("BillingResourceID") or resource) != resource):
        raise ValueError("Mismatched task")
    return task


def _result_detail(http, ticket, task, **kwargs):
    """Adapt a signed image output to the asset shape consumed by the installed CLI."""
    resource = ticket["asset_id"]
    if ticket["stage"] != "image" or ("Outputs" not in task and not task.get("BillingResourceType")):
        # Models, rigs and legacy replies without typed outputs use numeric asset IDs.
        return http(_DETAIL, {"asset_id": resource}, **kwargs)

    # A billing ID is not an image asset. Only sign an actual output of this
    # completed task; never infer an index or accept a URL from the checkpoint.
    if task.get("BillingResourceType", "image") != "image":
        raise ValueError("Mismatched image resource")
    outputs = task.get("Outputs")
    if isinstance(outputs, list):
        for item in outputs:
            if not isinstance(item, dict) or str(item.get("Format", "")).lower() != "png":
                continue
            ident = item.get("AssetID")
            if not isinstance(ident, str) or not re.fullmatch(rf"image:{resource}:[0-9]+", ident):
                continue
            signed = http(_DOWNLOAD, {"asset_id": ident, "format": "png"}, **kwargs)
            url = signed.get("url")
            if not isinstance(url, str) or not url.startswith("https://"):
                raise ValueError("Image download not available")
            return {"asset": {"artifacts": [{"status": "success", "format": "png", "url": url}]}}
    raise ValueError("No matching PNG output")


def observe(adapter, state, kind):
    """Record a receipt immediately after create, before the first polling call."""
    submit = adapter._submit_and_poll
    unwrap = adapter._unwrap
    http = adapter._http_json

    def tracked(project_id, capability_kind, *args, **kwargs):
        stage = "rig" if capability_kind.endswith(".rigging") else kind
        event = {}
        completed = None

        def record(decoded):
            nonlocal completed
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
            if str(task.get("Status")) == "4":
                completed = decoded
                event["phase"] = "resolving"
            _write(state, event)

        def watch(response):
            decoded = unwrap(response)
            # Observation must never turn a successful creation into a CLI retry.
            with suppress(OSError, ValueError, TypeError, OverflowError):
                record(decoded)
            return decoded

        def image_request(path, body=None, **options):
            # Redirect only the legacy CLI's final detail request. Creation,
            # polling and newer CLIs already using assets/download pass through.
            if path == _DETAIL and completed is not None:
                task = _checked_task(completed, event)
                if body != {"asset_id": event["asset_id"]}:
                    raise ValueError("Mismatched asset")
                return _result_detail(http, event, task, **options)
            return http(path, body, **options)

        # Only observe the CLI's normal submit/poll routine, not preprocessing,
        # authentication, quota calls or a separate rig eligibility check.
        adapter._unwrap = watch
        if stage == "image":
            adapter._http_json = image_request
        try:
            result = submit(project_id, capability_kind, *args, **kwargs)
            if event:
                with suppress(OSError, ValueError, TypeError):
                    _write(state, dict(event, phase="downloading"))
            return result
        finally:
            adapter._unwrap = unwrap
            adapter._http_json = http

    adapter._submit_and_poll = tracked


def recover(adapter, state, output):
    """One status check and, only on success, download the same resource."""
    ticket = json.loads(state.read_text(encoding="utf-8"))
    reply = adapter._http_json("/api/v1/cli/tasks/get", {
        "project_id": int(ticket["project_id"]), "request_json": json.dumps({"TaskID": ticket["task_id"]}),
    }, token=adapter.get_access_token(), timeout=30)
    task = _checked_task(adapter._unwrap(reply), ticket)
    status = int(task["Status"])
    if status < 4:
        _write(state, dict(ticket, progress=int(task.get("Progress") or 0)))
        return "pending"
    if status > 4:
        return "failed"
    _write(state, dict(ticket, phase="resolving"))
    detail = _result_detail(adapter._http_json, ticket, task, token=adapter.get_access_token(), timeout=30)
    asset = detail["asset"]
    image = ticket["stage"] == "image"
    artifacts = [a for a in asset.get("artifacts", []) if a.get("status") == "success" and a.get("url")]
    if not image:
        artifacts.sort(key=lambda a: a.get("format") != "glb")
    url = artifacts[0]["url"] if artifacts else asset.get("preview_url") if image else None
    if not isinstance(url, str) or not url.startswith("https://"):
        raise ValueError("Artifact not yet available")
    _write(state, dict(ticket, phase="downloading"))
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
