#!/usr/bin/env python3
"""Exercise stdio MCP against live Editor instances, or launch a disposable manual review."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

if __package__:
    from .test_stage3_mcp_and_templates import McpClient, REPO_ROOT
else:
    from test_stage3_mcp_and_templates import McpClient, REPO_ROOT


def call(client, op, error=None, **args):
    reply = client.call_tool("genesis_editor_" + op, args)
    if error:
        assert not reply["ok"] and reply["error"] == error, reply
    else:
        assert reply["ok"], reply
    return reply


def edit(uid, path, value):
    return {"uid": uid, "path": path, "value": value}


def run_scene(client, tmp, scene, args, previous=None):
    endpoint = tmp / "editor.sock"
    argv = [str(REPO_ROOT / "build/bin/genesis_editor"), "--backend", args.backend,
            "--assets", str(REPO_ROOT / "assets"), "--workspace", "3d", "--scene", str(scene),
            "--editor-socket", str(endpoint)]
    if not args.review:
        argv += ["--headless", "--frames", "240"]
        if args.captures:
            argv += ["--screenshot", str(args.captures / ("after.png" if previous else "before.png"))]
    proc = subprocess.Popen(argv, cwd=REPO_ROOT)
    try:
        deadline = time.monotonic() + 45
        while not endpoint.exists():
            if proc.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError(f"Editor failed to start, status {proc.poll()}")
            time.sleep(0.03)
        snapshot = call(client, "snapshot")
        by_name = {node["name"]: node["uid"] for node in snapshot["nodes"]}
        uids = [by_name["Sphere Lit"], by_name["Sphere Unlit"]]
        if previous:
            old_version, expected = previous
            call(client, "select", "version_conflict", version=old_version, uids=uids)
            assert not snapshot["dirty"]
            assert call(client, "inspect", uids=uids)["objects"] == expected
            print("[PASS] Saved values and UIDs survived restart. Stale session rejected.")
            scene.touch()
            call(client, "save", "file_changed", version=snapshot["version"])
            assert proc.wait(timeout=90) == 0
            return

        call(client, "select", version=snapshot["version"], uids=uids)
        initial = call(client, "inspect")
        assert initial["selection"] == uids and len(initial["objects"]) == 2
        assert "mesh" in initial["objects"][0]["components"]
        assert initial["schema"]["node.locked"]["readOnly"]
        version = initial["version"]
        edits = [edit(uids[0], "transform.position", [-3, 2.1, 1.4]),
                 edit(uids[1], "transform.scale", [1.65, 1.65, 1.65])]
        if not args.review:
            call(client, "apply", "version_conflict", version=snapshot["version"], edits=edits)
            for bad, error in [
                (edit(uids[1], "transform.position", [0, 1, "2"]), "invalid_value"),
                (edit(uids[1], "transform.rotation", [0, 0, 0, 0]), "expected_unit_quaternion"),
                (edit(uids[1], "node.locked", False), "unsupported_property"),
                (edit(uids[1], "light.intensity", 1), "unsupported_property"),
                (edit(uids[1], "node.name", "Sphere Lit"), "duplicate_name"),
                (edit(uids[1], "node.name", "__EditorMotionDriver"), "reserved_name"),
                (edit("0", "node.visible", False), "invalid_uid"),
                (edits[0], "duplicate_edit"),
            ]:
                fail = call(client, "apply", error, version=version, edits=[edits[0], bad])
                assert fail["index"] == 1 and call(client, "inspect") == initial
            call(client, "select", "invalid_uid", version=version, uids=[uids[1], "0"])
            assert call(client, "inspect") == initial
            print("[PASS] Atomic failures, unsupported fields, selection and stale versions.")
        original = scene.read_bytes()
        result = call(client, "apply", version=version, edits=edits)
        assert result["dirty"] and result["changed"] == 2 and scene.read_bytes() == original
        after = call(client, "inspect")
        assert after["objects"][0]["properties"]["transform.position"][1] > 2
        assert after["objects"][1]["properties"]["transform.scale"][0] > 1.6
        if args.review:
            print(f"\nReview copy: {scene}\nGENESIS_EDITOR_SOCKET={endpoint}\n"
                  "Gold sphere raised, cyan sphere enlarged. Use Edit > Undo / Redo, then Save and reopen. "
                  "Close the Editor to discard the temporary copy.", flush=True)
            assert proc.wait() == 0
            return
        call(client, "apply", "version_conflict", version=version, edits=edits)
        back = call(client, "undo", version=result["version"])
        assert not back["dirty"] and call(client, "inspect")["objects"] == initial["objects"]
        again = call(client, "redo", version=back["version"])
        assert again["dirty"] and call(client, "inspect")["objects"] == after["objects"]
        saved = call(client, "save", version=again["version"])
        assert not saved["dirty"] and scene.read_bytes() != original
        # First capture shows the baseline, second the saved edit in a new process.
        undo = call(client, "undo", version=saved["version"])
        assert undo["dirty"] and call(client, "inspect")["objects"] == initial["objects"]
        print("[PASS] Two live edits, one undo, redo, explicit save, undo after save.")
        assert proc.wait(timeout=90) == 0
        assert not endpoint.exists()
        return saved["version"], after["objects"]
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--review", action="store_true")
    parser.add_argument("--backend", default="metal")
    parser.add_argument("--captures", type=Path)
    args = parser.parse_args()
    if args.captures:
        args.captures = args.captures.resolve()
        args.captures.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="genesis-mcp-", dir="/tmp") as directory:
        tmp = Path(directory)
        scene = tmp / "review.scene.json"
        shutil.copyfile(REPO_ROOT / "assets/scenes/webgpu_showcase.scene.json", scene)
        os.environ["GENESIS_EDITOR_SOCKET"] = str(tmp / "editor.sock")
        client = McpClient()
        try:
            names = {t["name"] for t in client.request("tools/list")["result"]["tools"]}
            for op in ("snapshot", "inspect", "select", "apply", "undo", "redo", "save"):
                assert "genesis_editor_" + op in names
            previous = run_scene(client, tmp, scene, args)
            if not args.review:
                run_scene(client, tmp, scene, args, previous)
        finally:
            client.close()


if __name__ == "__main__":
    main()
