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
OUTPUTS = (COVER, PACKAGE, CHAT)
FOLDERS = {"scripts", "scenes", "textures", "audio", "maps", "models", "materials", "config",
           "fonts", "media", "animations", "shaders", "data", "sprites"}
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
    return name != "scripts/lib/studio.lua" and bool(EDITABLE.fullmatch(name))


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


def retire_backup(root, previous):
    """Only remove unchanged files owned by the obsolete one-step restore point."""
    if not previous:
        return
    with contextlib.suppress(OSError, ValueError, TypeError, KeyError, AttributeError):
        info = json.loads(previous)
        if not re.fullmatch("[a-f0-9]{32}", info["token"]):
            return
        backup = local(root, ".studio/" + info["token"])
        index = local(backup, "index.json")
        if index.read_bytes() != previous:
            return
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
        index.unlink()
        backup.rmdir()


def publish_changes(root, incoming, expected, changes, save_undo):
    # Store only replaced files, never the user's entire project or save data.
    folder = local(root, ".studio")
    folder.mkdir(exist_ok=True)
    pointer = local(root, UNDO)
    previous = pointer.read_bytes() if pointer.is_file() else None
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
        if save_undo:
            before = {key: expected.get(key) for key in changes}
            undo = dict(token=token, before=before, after=changes)
            (backup / "index.json").write_text(dump(undo), encoding="utf-8")
            replace_file(backup / "index.json", pointer)
        else:
            pointer.unlink()
    except Exception:
        for name in reversed(done):
            replace_file(local(backup, name) if expected.get(name) else None, local(root, name))
        shutil.rmtree(backup, ignore_errors=True)
        raise
    if not save_undo:
        shutil.rmtree(backup, ignore_errors=True)
    retire_backup(root, previous)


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
            publish_changes(root, source, record["base"], record["changes"], True)


def undo(root):
    with exclusive(root):
        info = json.loads(local(root, UNDO).read_text(encoding="utf-8"))
        if not re.fullmatch("[a-f0-9]{32}", info["token"]) or info["before"].keys() != info["after"].keys():
            raise ValueError("Invalid Studio restore point.")
        backup = local(root, ".studio/" + info["token"])
        publish_changes(root, backup, info["after"], info["before"], False)
