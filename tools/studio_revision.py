"""Stage a Genesis project outside the user's workspace. Only publish reviewed files."""
from __future__ import annotations

import contextlib
import difflib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tempfile
import uuid


MANIFEST = "genesis.project.json"
SCENE = "scenes/main.scene.json"
MAIN = "scripts/main.lua"
CHAT = ".studio/chat.json"
COVER = ".studio/preview.png"
PACKAGE = "packages/studio-verified.gpkg"
UNDO = ".studio/undo.json"
HISTORY_LIMIT = 8
OUTPUTS = (COVER, PACKAGE, CHAT)
FOLDERS = {"scripts", "scenes", "textures", "audio", "maps", "models", "materials", "config",
           "fonts", "media", "animations", "shaders", "data", "sprites", "prefabs", "vfx", "ai", "nav"}
PREFAB = re.compile(r"prefabs/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.prefab\.json")
VFX = re.compile(r"vfx/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.vfx\.json")
ANIM_GRAPH = re.compile(r"animations/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.animgraph\.json")
BT_TREE = re.compile(r"ai/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.bt\.json")
AUDIO_BUS = re.compile(r"audio/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.bus\.json")
EDITABLE = re.compile(r"(?:scripts/(?:main|lib/[\w-]+(?:/[\w-]+)*)\.lua|scenes/[\w-]+\.scene\.json)")
MODEL = re.compile(r"models/[A-Za-z0-9][A-Za-z0-9_-]{0,47}\.glb")
ASSET = re.compile(rf"(?:textures/(?:[\w-]+/)*[\w-]+\.png|audio/(?:[\w-]+/)*[\w-]+\.wav|{MODEL.pattern})")


def dump(obj):
    return json.dumps(obj, ensure_ascii=False, indent=2, allow_nan=False) + "\n"


def local(root, name):
    """Reject links even for currently absent output files, including their parents."""
    if (not isinstance(name, str) or not name or ":" in name or "\\" in name
            or any(p in ("", ".", "..") for p in name.split("/"))):
        raise ValueError(f"Not a project-relative file: {name}")
    path = root
    for part in name.split("/"):
        path = path / part
        if path.is_symlink():
            raise ValueError(f"Linked files are not supported: {name}")
    return path


def digest(path):
    if not path.exists():
        return None
    if not path.is_file():
        raise ValueError(f"Expected a file: {path.name}")
    h = hashlib.sha256()
    with path.open("rb") as src:
        for block in iter(lambda: src.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def sources(root):
    # Never copy a whole home directory, editor cache, saves, backups or previous exports.
    total = count = 0
    for base, dirs, files in os.walk(root):
        folder = Path(base)
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and d != "__pycache__"
                         and (folder != root or d in FOLDERS))
        for d in dirs:
            if (folder / d).is_symlink():
                raise ValueError(f"Linked project directory: {d}")
        for file in sorted(files):
            if file.startswith(".") or file.endswith((".gpkg", ".import", ".pyc")):
                continue
            if folder == root and file not in (MANIFEST, "GAME_DESIGN.md", "package.json"):
                continue
            path = folder / file
            if path.is_symlink() or not path.is_file():
                raise ValueError(f"Not a regular project file: {file}")
            count += 1
            total += path.stat().st_size
            if count > 4096 or total > 512 * 1024**2:
                raise ValueError("Studio review is limited to 4096 files / 512 MiB.")
            yield path.relative_to(root).as_posix()


def snapshot(root):
    return {name: digest(local(root, name)) for name in [*sources(root), *OUTPUTS, UNDO]}


def editable(name):
    return name != "scripts/lib/studio.lua" and bool(
        EDITABLE.fullmatch(name) or PREFAB.fullmatch(name) or VFX.fullmatch(name) or
        ANIM_GRAPH.fullmatch(name) or BT_TREE.fullmatch(name) or AUDIO_BUS.fullmatch(name)
    )


def allowed_change(name):
    return (name in (*OUTPUTS, "GAME_DESIGN.md") or editable(name) or bool(ASSET.fullmatch(name)))


def _check_new_models(changes):
    # New drafts also contain non-editable template files, but generated models still use strict paths.
    for name in changes:
        if (name.startswith("models/") or name.lower().endswith(".glb")) and not MODEL.fullmatch(name):
            raise ValueError("Use models/name.glb for generated models, without subfolders.")


def check_manifest(root):
    doc = json.loads(local(root, MANIFEST).read_text(encoding="utf-8"))
    if (doc.get("entry_scene") != SCENE or doc.get("asset_root", ".") not in (".", "./")
            or doc.get("script_language", "lua") != "lua" or not local(root, MAIN).is_file()
            or not local(root, SCENE).is_file()):
        raise ValueError("Game Agent needs a Lua project with scenes/main.scene.json and scripts/main.lua.")
    return doc


def checkout(root, project):
    check_manifest(root)
    base = snapshot(root)
    for name in base:
        if name in (*OUTPUTS, UNDO):
            continue
        dest = local(project, name)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(local(root, name), dest)
        if digest(dest) != base[name]:
            raise ValueError("Project changed while preparing. Save and retry.")
    return base


def review(root, work, base, new, title):
    project = work / "project"
    hashes = snapshot(project)
    changes = {name: h for name, h in hashes.items() if h and h != base.get(name)}
    if new:
        _check_new_models(changes)
    elif any(not allowed_change(name) for name in changes):
        raise ValueError("Validation changed an unexpected project file. No files were applied.")
    if not changes:
        return dict(summary="Playtest passed. Cover and package are already up to date.", files=[], diff="")
    diff = []
    for name in changes:
        if name in OUTPUTS or not (editable(name) or name == "GAME_DESIGN.md"):
            continue
        old = local(root, name).read_text(encoding="utf-8") if base.get(name) else ""
        after = local(project, name).read_text(encoding="utf-8")
        diff.extend(difflib.unified_diff(old.splitlines(), after.splitlines(), "before/" + name,
                                        "after/" + name, lineterm="", n=2))
    record = dict(root=str(root), new=new, base=base, changes=changes)
    (work / "review.json").write_text(dump(record), encoding="utf-8")
    return dict(summary=title, files=list(changes), diff="\n".join(diff)[:96000])


def replace_file(src, dest):
    dest.parent.mkdir(parents=True, exist_ok=True)
    if src is None:
        dest.unlink(missing_ok=True)
        return
    with tempfile.NamedTemporaryFile(dir=dest.parent, prefix=".studio-", delete=False) as f:
        temp = Path(f.name)
    try:
        shutil.copyfile(src, temp)
        os.replace(temp, dest)
    finally:
        temp.unlink(missing_ok=True)


def history(root):
    """One atomic pointer for both stacks. Existing single-step backups migrate on write."""
    pointer = local(root, UNDO)
    if not pointer.exists():
        return {"undo": [], "redo": []}
    raw = pointer.read_bytes()
    stacks = json.loads(raw)
    if isinstance(stacks, dict) and "token" in stacks:
        stacks = {"undo": [[stacks["token"], hashlib.sha256(raw).hexdigest()]], "redo": []}
    if (not isinstance(stacks, dict) or set(stacks) != {"undo", "redo"}
            or any(not isinstance(s, list) for s in stacks.values())):
        raise ValueError("Invalid Studio history.")
    refs = stacks["undo"] + stacks["redo"]
    seen = set()
    for ref in refs:
        if (not isinstance(ref, list) or len(ref) != 2 or not all(isinstance(x, str) for x in ref)
                or not re.fullmatch("[a-f0-9]{32}", ref[0]) or not re.fullmatch("[a-f0-9]{64}", ref[1])
                or ref[0] in seen or len(refs) > HISTORY_LIMIT):
            raise ValueError("Invalid Studio history entry.")
        seen.add(ref[0])
    return stacks


def restore_point(root, ref):
    token, checksum = ref
    backup = local(root, ".studio/" + token)
    index = local(backup, "index.json")
    raw = index.read_bytes()
    if hashlib.sha256(raw).hexdigest() != checksum:
        raise ValueError("Studio restore index changed.")
    info = json.loads(raw)
    if (not isinstance(info, dict) or info.get("token") != token
            or not isinstance(info.get("before"), dict) or not isinstance(info.get("after"), dict)
            or not info["before"] or info["before"].keys() != info["after"].keys()
            or not all(allowed_change(name) for name in info["before"])
            or any(h is not None and (not isinstance(h, str) or not re.fullmatch("[a-f0-9]{64}", h))
                   for side in ("before", "after") for h in info[side].values())):
        raise ValueError("Invalid Studio restore point.")
    return backup, info


def retire_backup(root, ref):
    """Only remove unchanged files owned by a retired restore point."""
    with contextlib.suppress(OSError, ValueError):
        backup, info = restore_point(root, ref)
        for name, expected in info["before"].items():
            if not expected or not allowed_change(name):
                continue
            path = local(backup, name)
            if digest(path) != expected:
                continue
            path.unlink()
            for parent in path.parents:
                if parent == backup:
                    break
                with contextlib.suppress(OSError):
                    parent.rmdir()
        local(backup, "index.json").unlink()
        backup.rmdir()


def publish_changes(root, incoming, expected, changes, stacks, direction="apply"):
    # Undo/redo save the inverse delta, including absent files. Commit the new
    # pointer last, before retiring any superseded backup or abandoned branch.
    folder = local(root, ".studio")
    folder.mkdir(exist_ok=True)
    pointer = local(root, UNDO)
    if direction == "apply":
        retired, stacks["redo"] = stacks["redo"], []
    else:
        retired = [stacks[direction].pop()]
    dest_stack = stacks["redo" if direction == "undo" else "undo"]
    if len(dest_stack) == HISTORY_LIMIT:
        retired.append(dest_stack.pop(0))
    token = uuid.uuid4().hex
    backup = folder / token
    backup.mkdir()
    done = []
    try:
        for name, new_hash in changes.items():
            if not allowed_change(name):
                raise ValueError(f"Cannot apply {name}")
            dest = local(root, name)
            if digest(dest) != expected.get(name):
                raise ValueError(f"{name} was changed outside Studio. Reopen and retry.")
            if expected.get(name):
                replace_file(dest, local(backup, name))
            src = local(incoming, name) if new_hash else None
            if src and digest(src) != new_hash:
                raise ValueError(f"Staged file changed: {name}. Create a new draft.")
            replace_file(src, dest)
            done.append(name)
        before = {key: expected.get(key) for key in changes}
        index = backup / "index.json"
        index.write_text(dump(dict(token=token, before=before, after=changes)), encoding="utf-8")
        dest_stack.append([token, digest(index)])
        pending = backup / "pending.json"
        pending.write_text(dump(stacks), encoding="utf-8")
        os.replace(pending, pointer)
    except Exception:
        for name in reversed(done):
            replace_file(local(backup, name) if expected.get(name) else None, local(root, name))
        shutil.rmtree(backup, ignore_errors=True)
        raise
    for ref in retired:
        retire_backup(root, ref)


@contextlib.contextmanager
def exclusive(root):
    folder = local(root, ".studio")
    folder.mkdir(exist_ok=True)
    lock = folder / "applying"
    try:
        lock.mkdir()
    except FileExistsError:
        raise ValueError("Another Studio update is in progress. Check .studio/applying.")
    try:
        yield
    finally:
        lock.rmdir()


def apply(root, work):
    record = json.loads((work / "review.json").read_text(encoding="utf-8"))
    if str(root) != record["root"] or root.is_symlink():
        raise ValueError("The review belongs to a different project.")
    source = work / "project"
    if record["new"]:
        _check_new_models(record["changes"])
        root.parent.mkdir(parents=True, exist_ok=True)
        root.mkdir()  # Never merge a new project into an existing folder.
        try:
            if {k: v for k, v in snapshot(source).items() if v} != record["changes"]:
                raise ValueError("Draft changed. Generate it again.")
            for name in record["changes"]:
                replace_file(local(source, name), local(root, name))
        except Exception:
            # Only remove files from our own draft, not concurrent user additions.
            for name, h in record["changes"].items():
                path = local(root, name)
                if digest(path) == h:
                    path.unlink()
            for path, _, _ in os.walk(root, topdown=False):
                with contextlib.suppress(OSError):
                    Path(path).rmdir()
            raise
    else:
        with exclusive(root):
            if snapshot(root) != record["base"]:
                raise ValueError("Project changed since review. Discard this draft and regenerate.")
            publish_changes(root, source, record["base"], record["changes"], history(root))


def undo(root, *, redo=False):
    direction = "redo" if redo else "undo"
    with exclusive(root):
        stacks = history(root)
        if not stacks[direction]:
            raise ValueError(f"No Studio update to {direction}.")
        backup, info = restore_point(root, stacks[direction][-1])
        publish_changes(root, backup, info["after"], info["before"], stacks, direction)
