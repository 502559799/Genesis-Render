"""Editor creation -> portable package -> real Player input and capture, without a model."""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile


BIN = Path(__file__).resolve().parents[1] / "build" / "bin"
GAMES = {
    "2d_top_down": "赛博霓虹弹幕躲避游戏，速度1.25，每秒奖励15分",
    "2d_arcade": "海洋主题收集街机",
    "2d_ui_card": "日落主题卡牌对战",
    "2d_platformer": "森林平台跳跃",
    "3d_physics_arcade": "3D 物理街机",
}


def run(args, stdin=None):
    result = subprocess.run(args, input=stdin, capture_output=True, text=True, timeout=75)
    if result.returncode or "[ERROR]" in result.stderr or "[ERROR]" in result.stdout:
        raise RuntimeError(f"{args}: {result.returncode}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def play(game, backend, package, sandbox):
    def press(key, frames=2):
        return {"type": "press", "key": key, "frames": frames}

    if game == "2d_ui_card":
        actions = [{"type": "click_button", "id": i} for i in ("start", "card_strike", "card_strike", "card_strike")]
    else:
        actions = [press("space"), press("d", 10)]
        if game == "2d_top_down":
            actions.append({"type": "wait", "frames": 60})
    commands = [
        {"op": "open", "package": str(package), "backend": backend, "asset_root": str(sandbox),
         "width": 640, "height": 360, "headless": True, "fixed_dt": 1 / 60},
        {"op": "act", "actions": actions},
        {"op": "inspect"},
        {"op": "capture", "path": str(sandbox / (game + ".png"))},
        {"op": "close"},
    ]
    result = run([BIN / "genesis_player", "--backend", backend, "--playtest-ipc"],
                 "".join(json.dumps({**cmd, "id": i}) + "\n" for i, cmd in enumerate(commands)))
    records = [json.loads(line) for line in result.splitlines() if line.startswith("{")]
    assert len(records) == len(commands), result
    assert all(r["ok"] and not r.get("script_errors") for r in records), result
    assert not records[3]["is_blank"], result
    start, end = records[0]["snapshot"], records[2]["snapshot"]
    if game == "2d_ui_card":
        assert end["phase"] == "victory" and end["enemy_hp"] == 0, end
        assert end["wins"] == start["wins"] + 1 and end["points"] == start["points"] + 10, end
    elif game == "3d_physics_arcade":
        assert end["x"] > 0 and end["height"] > 0 and end["jumps"] == 1 and end["score"] == 10, end
    elif game == "2d_top_down":
        assert end["px"] > 320 and end["score"] == 15 and end["waves"] > 0, end
    else:
        assert end["phase"] == "play" and end["px"] > start["px"], end
    print(f"[PASS] {backend} {game}: {end}", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--backends", default="metal")
    backends = parser.parse_args().backends.split(",")
    with tempfile.TemporaryDirectory(prefix="genesis_studio_e2e_") as root:
        for game, prompt in GAMES.items():
            project = Path(root) / ("Game " + game)
            package = project.with_suffix(".gpkg")
            run([BIN / "genesis_editor", "--headless", "--backend", backends[0], "--new-game", project,
                 "--game-prompt", prompt, "--frames", "8", "--export-package", package])
            manifest = json.loads((project / "genesis.project.json").read_text())
            assert manifest["archetype"] == game
            # Prevent a missing dependency from succeeding via the original project.
            project.rename(project.with_name("closed " + game))
            for backend in backends:
                sandbox = Path(root) / backend / game
                sandbox.mkdir(parents=True)
                play(game, backend, package, sandbox)


if __name__ == "__main__":
    main()
