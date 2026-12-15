"""Local Editor tools. The operator, never an MCP argument, chooses the socket."""
import json
import os
from pathlib import Path
import socket
import stat


_UID = {"type": "string", "pattern": "^[1-9][0-9]*$"}
_UIDS = {"type": "array", "items": _UID, "uniqueItems": True, "maxItems": 256}
_EDITS = {
    "type": "array", "minItems": 1, "maxItems": 256,
    "items": {
        "type": "object",
        "properties": {"uid": _UID, "path": {"type": "string"}, "value": {}},
        "required": ["uid", "path", "value"], "additionalProperties": False,
    },
}


def _tool(op, description, fields=None, *, read=False):
    props = {} if read else {"version": {"type": "string", "description": "Exact version from the latest read."}}
    props.update(fields or {})
    return {
        "name": "genesis_editor_" + op,
        "description": description,
        "inputSchema": {
            "type": "object", "properties": props, "required": [] if read else list(props),
            "additionalProperties": False,
        },
    }


TOOLS = [
    _tool("snapshot", "Read the open 2D/3D Editor scene tree, selection, version and history. "
          "Requires GENESIS_EDITOR_SOCKET pointing at the Editor --editor-socket.", read=True),
    _tool("inspect", "Read named UIDs or current selection, attached components, properties, schema and version. "
          "Transform rotation is a unit quaternion [x,y,z,w], colors are RGBA.", {"uids": _UIDS}, read=True),
    _tool("select", "Replace the live Editor selection. Last UID is primary, [] clears it.", {"uids": _UIDS}),
    _tool("apply", "Atomically edit inspected properties by explicit UID as one undo step. No autosave. "
          "On conflict re-read and review changes. Do not retry blindly.", {"edits": _EDITS}),
    _tool("undo", "Undo the top live Editor history entry, which can include human edits. Check the undo label first."),
    _tool("redo", "Redo the next Editor history entry. Check the redo label first."),
    _tool("save", "Save the entire current scene including unsaved human edits. Only use with user approval to save."),
]
OPS = {tool["name"]: tool["name"].removeprefix("genesis_editor_") for tool in TOOLS}


def call(name, args):
    path = Path(os.environ.get("GENESIS_EDITOR_SOCKET", ""))
    if not path.is_absolute() or not hasattr(socket, "AF_UNIX"):
        return {"ok": False, "error": "Set GENESIS_EDITOR_SOCKET to an absolute Editor --editor-socket path on macOS/Linux."}
    if not isinstance(args, dict) or "op" in args:
        return {"ok": False, "error": "bad_request"}
    try:
        directory = path.parent.lstat()
        endpoint = path.lstat()
        if (not stat.S_ISDIR(directory.st_mode) or directory.st_mode & 0o077 or
                directory.st_uid != os.geteuid() or not stat.S_ISSOCK(endpoint.st_mode) or
                endpoint.st_uid != os.geteuid()):
            return {"ok": False, "error": "unsafe_editor_socket"}
        payload = json.dumps(dict(args, op=OPS[name]), allow_nan=False).encode() + b"\n"
        if len(payload) > 65536:
            return {"ok": False, "error": "request_too_large"}
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
            client.settimeout(10)
            client.connect(str(path))
            client.sendall(payload)
            with client.makefile("rb") as stream:
                reply = stream.readline(8 << 20)
                if not reply.endswith(b"\n"):
                    raise ValueError("Incomplete or oversized Editor response")
                return json.loads(reply)
    except (OSError, ValueError) as exc:
        return {"ok": False, "error": f"Editor IPC: {exc}. Re-read state before retrying a write."}
