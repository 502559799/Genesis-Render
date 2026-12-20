"""Host-controlled, resumable asset jobs for an unpublished Game Studio draft."""

import hashlib
import json
import os
import tempfile
import time
from pathlib import Path

import studio_revision as rev


class AssetRetry(RuntimeError):
    """Return to the price review before retrying any outstanding work."""

    can_local_background = False
    check_original = False


def asset_spec(project, item):
    """Read the actual staged dimensions, including normalized provider output."""
    from PIL import Image

    spec = dict(kind=item["kind"], path=item["path"])
    if item["kind"] in ("sprite", "background", "concept"):
        with Image.open(rev.local(project, item["path"])) as image:
            width, height = image.size
        frames = item.get("frames", 1)
        if width % frames:
            raise ValueError(f"{item['path']} cannot be divided into {frames} horizontal frames.")
        spec.update(width=width, height=height, frames=frames, layout="horizontal" if frames > 1 else "single",
                    frame_width=width // frames, frame_height=height)
        if item["kind"] == "sprite" and "role" in item:
            spec["role"] = item["role"]
    return spec


def _estimate(items, local_background=""):
    from genesis_asset_hub import PROVIDER_CREDIT_LIMITS
    from studio_providers import quote

    # A reference is a single external image job, not an additional type of service.
    jobs = [dict(i, kind="sprite" if i["kind"] == "concept" else i["kind"],
                 prompt=i.get("prompt", Path(i["path"]).stem)) for i in items if i["path"] != local_background]
    estimate = quote(jobs) if jobs else dict(calls={}, fingerprint="offline",
                                             text="No external assets to submit. New asset cost: 0 credits.")
    calls = estimate["calls"]
    if set(calls) != {i["path"] for i in jobs}:
        raise ValueError("The quote does not match the requested assets.")
    for item in jobs:
        options = calls[item["path"]]
        limit = PROVIDER_CREDIT_LIMITS["3d" if item["kind"] == "model" else "image"]
        if (set(options) != {"capability", "max_credits"} or type(options["max_credits"]) is not int
                or not 0 < options["max_credits"] <= limit or not isinstance(options["capability"], str)):
            raise ValueError("Invalid provider budget. Check the local provider configuration.")
    # Balance can change without changing the quote. Bind consent to the actual
    # submission, including every prompt, upload, rigging flag and per-call cap.
    payload = json.dumps([items, local_background, calls, estimate["fingerprint"]], sort_keys=True, allow_nan=False)
    return estimate, hashlib.sha256(payload.encode()).hexdigest()


def _review_text(estimate, draft, changed):
    lines = ["Asset plan changed. Please review again." if changed else "Review external asset jobs"]
    if draft.completed_assets:
        lines.append("Already verified, no new charge: " + ", ".join(draft.completed_assets))
    if draft.local_background:
        lines.append(f"LOCAL background: {draft.local_background} (0 credits). On approval Studio will draw a "
                     "procedural replacement. No new image request for this file. This does not cancel or "
                     "refund the original job.")
    elif draft.failed_asset:
        if draft.source_image:
            lines.append("Local processing could not verify the original PNG. It is still in this draft.")
        lines.append(f"New submission for {draft.failed_asset}. Check previous charges before approving.")
    lines.append(estimate["text"])
    if estimate["calls"]:
        lines.append("Descriptions to send (plus formatting instructions):")
    for item in draft.pending_assets:
        if item["path"] == draft.local_background:
            continue
        kind = item["kind"]
        if kind == "sprite":
            kind += f", {item.get('frames', 1)} frame(s)"
        lines.append(f"{item['path']} ({kind}): {item.get('prompt', Path(item['path']).stem)}")
        if item.get("parts"):
            lines.append("Owns: " + ", ".join(item["parts"]))
        if item.get("anchor"):
            lines.append("Interaction pivot: " + item["anchor"])
        if item.get("face_camera"):
            lines.append("Face the low/open side toward the camera.")
        if item.get("image"):
            lines.append("Upload this draft's concept to the 3D service: " + item["image"])
        if item.get("rig"):
            lines.append("Also request automatic humanoid rigging.")
    lines.append("Text and visual model charges are separate.")
    return "\n".join(lines)


def _publish_model(output, dest, rig):
    from studio_models import inspect_glb

    if output.is_symlink() or not output.is_file() or output.stat().st_nlink != 1:
        raise ValueError("The 3D provider did not produce an independent GLB file.")
    metadata = inspect_glb(output, require_rig=rig, include_geometry=True)
    dest.parent.mkdir(exist_ok=True)
    os.link(output, dest, follow_symlinks=False)
    return dict(kind="model", path="models/" + dest.name, **metadata)


def _model(server, project, item, options, specs):
    from studio_providers import failure_message

    name = item["path"]
    dest = rev.local(project, name)
    rig = item.get("rig", False)
    args = dict(options, prompt=item["prompt"], provider="external", auto_rig=rig, face_limit=24000 if rig else 40000)
    if "image" in item:
        # Only a validated, locally staged concept from this batch can be uploaded.
        image = item["image"]
        if not any(s["kind"] == "concept" and s["path"] == image for s in specs):
            raise ValueError("Missing verified concept from this draft.")
        path = rev.local(project, image)
        if not path.is_file() or path.stat().st_nlink != 1:
            raise ValueError("Concept is no longer available.")
        args["image_path"] = str(path)
    with tempfile.TemporaryDirectory(dir=project, prefix=".studio-model-") as folder:
        output = Path(folder) / "model.glb"
        try:
            result = server.call_tool("genesis_generate_3d_asset", dict(args, out_glb=str(output)))
        except Exception:
            result = {}
        if (not isinstance(result, dict) or result.get("ok") is not True
                or result.get("provider") != "external" or result.get("fallback")):
            raise ValueError("External 3D generation failed. " + failure_message(result))
        return _publish_model(output, dest, rig)


def _image_key(item):
    return hashlib.sha256(json.dumps(item, sort_keys=True, allow_nan=False).encode()).hexdigest()


def _keep_image(draft, project, data, receipt):
    """Keep only the current failed image in the private work directory, outside the project."""
    if not data or len(data) > 8 * 1024 * 1024:
        return False
    try:
        target = rev.local(project.parent, "original-image.png")
        with tempfile.TemporaryDirectory(dir=project.parent, prefix=".studio-source-") as temp:
            tmp = Path(temp) / "source.png"
            tmp.write_bytes(data)
            tmp.replace(target)
    except (OSError, ValueError):
        return False
    draft.source_image = dict(sha256=hashlib.sha256(data).hexdigest(),
                              item=_image_key(draft.pending_assets[0]), receipt=receipt)
    return True


def _stage_image(project, item, record, output):
    # Never accept a file path from a receipt. Reprocess an independent copy:
    # normalization overwrites the input and must not destroy the original.
    source = rev.local(project.parent, "original-image.png")
    if (record.get("item") != _image_key(item) or not source.is_file() or source.stat().st_nlink != 1
            or not 0 < source.stat().st_size <= 8 * 1024 * 1024):
        raise ValueError("Original image missing or changed.")
    rev.replace_file(source, output)
    if rev.digest(output) != record.get("sha256"):
        raise ValueError("Original image content changed.")


def _complete(draft, spec, project, report):
    name = spec["path"]
    if name == draft.local_background:
        for item in draft.assembly:
            if item["path"] == name:
                item["provider"] = "local"
    if spec["kind"] != "model":
        draft.remaining_media_bytes -= rev.local(project, name).stat().st_size
    else:
        # Keep assembly instructions local to the draft, including recovered jobs.
        item = draft.pending_assets[0]
        spec.update({k: item[k] for k in ("parts", "face_camera", "anchor") if k in item})
    draft.task["asset_specs"].append(spec)
    draft.completed_assets.append(name)
    draft.pending_assets.pop(0)
    draft.local_background = draft.failed_asset = ""
    draft.remote_job = {}
    draft.source_image = {}
    report(f"Verified {name}. {len(draft.pending_assets)} job(s) remaining.")


def _recover(draft, project, report):
    """Reprocess the original PNG locally or fetch the recorded job. Never generate."""
    from studio_checks import recover_image
    from studio_provider_run import lookup, track

    item = draft.pending_assets[0]
    name = item["path"]
    cached = draft.source_image
    try:
        dest = rev.local(project, name)
        with tempfile.TemporaryDirectory(dir=project, prefix=".studio-recover-") as tmp:
            output = Path(tmp) / dest.name
            if cached:
                report(f"Reprocessing original PNG locally: {name}")
                _stage_image(project, item, cached, output)
            elif not lookup(draft.remote_job, item, output, report):
                # Terminal remote failure. A fresh quote still needs explicit consent.
                draft.remote_job = {}
                if item["kind"] == "background":
                    # Checking first must not lock the user into a paid retry.
                    raise AssetRetry(f"{name}: Original task has no usable result. Choose a local background "
                                     "or review a new image request. No new job was submitted.")
                return
            attempt = track(name, report)
            try:
                if item["kind"] == "model":
                    spec = _publish_model(output, dest, item.get("rig", False))
                else:
                    with attempt:
                        recover_image(project, item, output, draft.remaining_media_bytes)
                    spec = asset_spec(project, item)
            except ValueError:
                if cached:
                    # Avoid a retry loop. Only show a new quote; never submit it.
                    report("Original PNG still failed validation. A replacement requires approval.")
                    return
                _keep_image(draft, project, attempt.source_png, draft.remote_job)
                draft.remote_job = {}
                raise
    except (OSError, ValueError) as exc:
        detail = str(exc) if isinstance(exc, ValueError) else "Could not stage the downloaded asset."
        raise AssetRetry(f"{name}: {detail} No new job was submitted.") from None
    _complete(draft, spec, project, report)


def process_pending(draft, project, server, approved, report, *, budget_seconds=3600):
    """Return a review string, or finish the batch. Never retry a paid call in a loop."""
    from studio_checks import generate_assets
    from studio_provider_run import track, time_limit

    deadline = time.monotonic() + budget_seconds
    items = draft.pending_assets
    # A checkpoint may predate ownership metadata or hold only part of an
    # assembly. Never rebuild that queue from the plan or resubmit a verified file.
    seen = {path.lower() for path in draft.completed_assets}
    for item in items:
        name = item["path"].lower()
        if name in seen or rev.local(project, item["path"]).exists():
            raise AssetRetry(f"{item['path']}: duplicate or already staged asset. No new job was submitted.")
        seen.add(name)
    if draft.local_background and (not items or items[0]["kind"] != "background"
                                   or items[0]["path"] != draft.local_background):
        raise AssetRetry("Local background no longer matches the pending plan.")
    if draft.remote_job and not draft.local_background:
        if approved or not items:
            raise AssetRetry("Check the original task before requesting a new quote.")
        _recover(draft, project, report)
    elif draft.source_image and not approved and not draft.local_background:
        if not items or items[0]["path"] != draft.failed_asset:
            raise AssetRetry("The original image no longer matches the pending asset.")
        _recover(draft, project, report)
    report("Checking capabilities, prices and available credits")
    try:
        estimate, digest = _estimate(items, draft.local_background)
    except ValueError as exc:
        draft.asset_approval = ""
        raise AssetRetry(str(exc)) from None
    except (OSError, RuntimeError, KeyError, TypeError):
        draft.asset_approval = ""
        raise AssetRetry("Could not verify the provider quote. Check the local CLI and review again.") from None
    if not approved or draft.asset_approval != digest:
        draft.asset_approval = digest
        return _review_text(estimate, draft, changed=approved)

    draft.asset_approval = ""  # Consent is consumed even if the first request fails.
    while items:
        item = items[0]
        name = item["path"]
        local = name == draft.local_background
        if not local and time.monotonic() + time_limit(item) + 90 > deadline:
            raise AssetRetry(f"Paused before {name} to preserve the draft. Review the remaining cost to continue.")
        # Only an approved replacement can supersede a retained source.
        draft.source_image = {}
        attempt = track(name, report)
        try:
            with attempt:
                if item["kind"] == "model":
                    report("Generating " + name + (" with automatic rigging" if item.get("rig") else ""))
                    spec = _model(server, project, item, estimate["calls"][name], draft.task["asset_specs"])
                else:
                    generate_assets(server, project, [item], report, provider="procedural" if local else "external",
                                    image_options=estimate["calls"].get(name), byte_limit=draft.remaining_media_bytes)
                    spec = asset_spec(project, item)
                    if local:
                        spec["provider"] = "procedural"
        except (ValueError, OSError) as exc:
            draft.failed_asset = name
            reason = str(exc) if isinstance(exc, ValueError) else "Unable to stage the generated file locally."
            if _keep_image(draft, project, attempt.source_png, attempt.receipt):
                task = f" Task {attempt.receipt['task_id']} saved." if attempt.receipt else ""
                raise AssetRetry(f"{name}: {reason}{task} Original PNG kept. Check the original task "
                                 "to retry locally before reviewing any new submission.") from None
            if attempt.receipt:
                reason = attempt.result_error or reason
                draft.remote_job = attempt.receipt
                raise AssetRetry(f"{name}: {reason} Task {attempt.receipt['task_id']} saved. "
                                 "Check the original job before any new submission.") from None
            raise AssetRetry(f"{name}: {reason} Completed files are kept. Check the provider's task history "
                             "before approving a retry; the failed job may already have been charged.") from None
        _complete(draft, spec, project, report)
    return ""
