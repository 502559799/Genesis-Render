"""Run Relay Arena in two actual Player processes on loopback. Needs a desktop GPU."""
import argparse
import json
from pathlib import Path
import subprocess
import time
import tempfile

ROOT = Path(__file__).resolve().parents[1]


class Player:
    def __init__(self, opts, role, port):
        self.proc = subprocess.Popen(
            [str(opts.player), "--playtest-ipc", "--backend", opts.backend,
             "--net-" + role, f"127.0.0.1:{port}"],
            cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            source = {"package": str(opts.package.resolve())} if opts.package else {
                "scene": "assets/scenes/relay_arena.scene.json"}
            self.initial = self.call("open", **source, asset_root=opts.asset_root, width=960, height=540,
                                     headless=True, fixed_dt=1 / 60)
            assert self.initial["multiplayer"]["objects"] == 3, self.initial["multiplayer"]
        except BaseException:
            self.close()
            raise

    def call(self, op, **params):
        self.proc.stdin.write(json.dumps(dict(op=op, params=params)) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"Player exited during {op}")
        result = json.loads(line)
        assert result.get("ok"), result.get("error", result)
        assert not result.get("script_errors"), result["script_errors"]
        return result

    def step(self, frames=1, **action):
        self.call("act", actions=[action or dict(type="wait", frames=frames)])
        data = self.call("inspect")
        assert "snapshot" in data, (data["multiplayer"], data.get("snapshot_error"))
        return data["snapshot"]

    def close(self):
        if self.proc.poll() is None:
            try:
                self.call("close")
                self.proc.wait(timeout=5)
            finally:
                if self.proc.poll() is None:
                    self.proc.kill()
                    self.proc.wait()


def connect(host, guest):
    for _ in range(45):
        time.sleep(.04)
        a, b = host.step(), guest.step()
        if a["connected"] and b["connected"]:
            assert (a["role"], b["role"]) == ("host", "client")
            return a, b
    raise RuntimeError("Failed to connect", a, b)


def verify(opts):
    host = Player(opts, "host", 0)
    guest = None
    try:
        port = host.initial["multiplayer"]["local_port"]
        guest = Player(opts, "join", port)
        a, b = connect(host, guest)
        if opts.package:
            cache = Path(opts.asset_root) / ".package_cache"
            sessions = set(cache.glob(".session-*"))
            assert len(sessions) == 2 and all((s / "scripts/relay_arena.lua").is_file() for s in sessions)
        assert a["phase"] == b["phase"] == 0
        # The client cannot serve or reset the match.
        guest.step(type="press", key="space")
        assert host.step()["phase"] == 0
        assert host.step(type="click", x=480, y=325)["phase"] == 1
        time.sleep(.04)
        guest.step(type="key_down", key="s")
        time.sleep(.04)
        host.step(type="key_down", key="w")
        host.step(4)
        a = host.step(type="key_up", key="w")
        guest.step(type="key_up", key="s")
        assert a["left"] < -.3 and a["right"] > .3, a
        time.sleep(.04)
        guest.step()
        time.sleep(.04)
        a, b = host.step(), guest.step(12)
        assert abs(a["right"] - b["right"]) < .02 and abs(a["left"] - b["left"]) < .02, (a, b)
        print("Opposing inputs replicated", a, flush=True)
        host.step(43)
        time.sleep(.04)
        a, b = host.step(), guest.step(12)
        assert abs(a["x"]) > 1 and abs(a["x"] - b["x"]) < .02, (a, b)
        if opts.captures:
            opts.captures.mkdir(parents=True, exist_ok=True)
            for name, player in (("host", host), ("guest", guest)):
                shot = player.call("capture", path=str(opts.captures.resolve() / (name + ".png")))
                assert not shot["is_blank"], shot
                print(name, shot, flush=True)
        guest.close()
        guest = None
        if opts.package:
            assert len(set(cache.glob(".session-*")) & sessions) == 1
        time.sleep(.04)
        paused = host.step()
        assert not paused["connected"] and paused["phase"] == 1, paused
        assert paused == host.step(15), paused
        guest = Player(opts, "join", port)
        a, b = connect(host, guest)
        assert a["phase"] == b["phase"] == 1 and abs(a["x"] - b["x"]) < .02, (a, b)
        print("Paused, rejoined and resumed", b, flush=True)
        for _ in range(48):
            guest.step()
            host.step(24)
            time.sleep(.04)
            a, b = host.step(), guest.step(3)
            assert (a["cyan"], a["coral"], a["phase"]) == (b["cyan"], b["coral"], b["phase"]), (a, b)
            if a["phase"] in (2, 3):
                break
        assert max(a["cyan"], a["coral"]) == 5 and a["phase"] in (2, 3), a
        print("Match over", b, flush=True)
        host.step(type="press", key="space")
        time.sleep(.04)
        a, b = host.step(), guest.step()
        for state in (a, b):
            assert state["phase"] == 1 and state["cyan"] == state["coral"] == 0, state
        print("Restart replicated", b, flush=True)
    finally:
        if guest:
            guest.close()
        host.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--player", type=Path, default=ROOT / "build/bin/genesis_player")
    parser.add_argument("--backend", default="metal")
    parser.add_argument("--package", type=Path)
    parser.add_argument("--captures", type=Path)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="genesis-relay-") as scratch:
        options.asset_root = scratch if options.package else "assets"
        verify(options)
        if options.package:
            assert not list((Path(scratch) / ".package_cache").glob(".session-*"))
            print("Private package caches released")
