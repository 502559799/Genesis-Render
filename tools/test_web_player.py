"""Opt-in Chrome/WebGPU acceptance. Requires playwright and a built Web Player."""
import argparse
import contextlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import genesis_cli


@contextlib.contextmanager
def serve(path):
    with subprocess.Popen([sys.executable, "-B", genesis_cli.__file__, "preview-web", str(path), "--port", "0"],
                          stdout=subprocess.PIPE, text=True) as proc:
        try:
            url = proc.stdout.readline().strip()
            assert url.startswith("http://127.0.0.1:"), url
            yield url
        finally:
            proc.terminate()
            proc.wait(timeout=5)


def inspect(page):
    page.evaluate("window.__genesisPlayer.inspectRequested = true")
    page.wait_for_function("!window.__genesisPlayer.inspectRequested", timeout=5000)
    state = page.evaluate("window.__genesisPlayer.inspection")
    assert state["font_ready"] and not state["script_errors"] and not state["last_scene_error"], state
    return state


def load(page, url, size=(640, 360)):
    page.goto(url)
    page.wait_for_function("""window.__genesisError ||
        (window.__genesisPlayer?.presented && window.__genesisPlayer.frames >= 6)""", timeout=60000)
    status = page.evaluate("window.__genesisPlayer")
    assert status and not status["error"] and status["hasPackage"] and status["alive"], status
    assert status["backend"] == "webgpu" and not status["scriptErrorCount"], status
    assert not page.locator("#hud-bar").is_visible()
    state = inspect(page)
    assert (state["width"], state["height"]) == size, state
    print(url, status["device"], state["width"], state["height"], state.get("snapshot"), flush=True)
    return state


def play(page, url, screenshot):
    state = load(page, url)
    assert state["snapshot"]["phase"] == "title"
    box = page.locator("canvas").bounding_box()
    assert abs(box["width"] / box["height"] - 16/9) < .01, box
    # Deliberately letterboxed: use real DOM input, not the Lua playtest bridge.
    page.mouse.click(box["x"] + box["width"] / 2, box["y"] + box["height"] * .76, delay=90)
    snap = inspect(page)["snapshot"]
    assert snap["phase"] == "play", snap
    page.keyboard.press(str(snap["target"]), delay=80)
    snap = inspect(page)["snapshot"]
    assert snap["score"] > 0 and snap["hits"] == 1, snap
    if screenshot:
        page.screenshot(path=screenshot)
    for _ in range(3):
        page.keyboard.press(str(snap["target"] % 4 + 1), delay=80)
        snap = inspect(page)["snapshot"]
    assert snap["lives"] == 0 and snap["best"] > 0, snap
    page.wait_for_function("window.__genesisPlayer.frames > " + str(inspect(page)["frame"] + 8))
    assert load(page, url)["snapshot"]["best"] == snap["best"]
    print("Click, keys, score, game over, IndexedDB reload passed", flush=True)


def run(root, args):
    from playwright.sync_api import sync_playwright

    with sync_playwright() as pw:
        browser = pw.chromium.launch(channel=args.channel, headless=True)
        page = browser.new_page(viewport={"width": 1000, "height": 720})
        errors = []
        page.on("pageerror", lambda error: errors.append(str(error)))
        page.on("console", lambda msg: print(msg.text[:600], flush=True)
                if args.verbose or msg.type == "error" else None)
        try:
            for template in args.templates:
                project = root / ("project " + template)
                if args.editor:
                    subprocess.run([args.editor, "--headless", "--backend", "metal", "--new-game", project,
                                    "--game-template", template, "--frames", "8", "--export-package",
                                    project.with_suffix(".gpkg")], check=True, stdout=subprocess.DEVNULL)
                else:
                    subprocess.run([sys.executable, "-B", genesis_cli.__file__, "init", str(project),
                                    "--archetype", template, "--name", template], check=True)
                result = genesis_cli.export_web_bundle(project, root / template)
                assert result["ok"], result
                with serve(root / template) as url:
                    if template == "2d_reflex":
                        play(page, url, args.screenshot)
                    else:
                        load(page, url)
                pkg = project.with_suffix(".gpkg") if args.editor else Path(result["gpkg"])
                again = genesis_cli.export_web_bundle(pkg, root / "packed")
                assert again["ok"] and again["window"] == result["window"], again
                with serve(root / "packed") as url:
                    load(page, url)
                assert not errors, errors
            result = genesis_cli.export_web_bundle(pkg, root / "portrait", width=360, height=640)
            assert result["ok"], result
            with serve(root / "portrait") as url:
                load(page, url, (360, 640))
                box = page.locator("canvas").bounding_box()
                assert abs(box["width"] / box["height"] - 9/16) < .01, box
            # A native WebGPU run can use system font files. Verify the actual
            # browser runtime also bakes the scene's CJK glyphs on demand.
            scene = project / "scenes/main.scene.json"
            doc = json.loads(scene.read_text(encoding="utf-8"))
            doc["entities"].append(dict(name="WebCaption", components=dict(
                ui_layout=dict(size=[180, 36]), ui_widget=dict(kind="label", id="web_caption", text="第 1 回合"))))
            scene.write_text(json.dumps(doc, ensure_ascii=False), encoding="utf-8")
            result = genesis_cli.export_web_bundle(project, root / "caption")
            assert result["ok"], result
            with serve(root / "caption") as url:
                state = load(page, url)
                assert any(w.get("id") == "web_caption" for w in state["ui_widgets"]), state
                assert state["missing_glyphs"] == 0, state
            page.route("**/game.gpkg", lambda route: route.fulfill(status=404))
            with serve(root / "packed") as url:
                page.goto(url)
                page.wait_for_function("!!window.__genesisError", timeout=10000)
                assert "404" in page.locator("#status").inner_text()
                assert "hidden" in page.locator("#drop-overlay").get_attribute("class")
        finally:
            print(page.evaluate("document.getElementById('status')?.textContent"), errors)
            browser.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("templates", nargs="*", default=["2d_reflex", "3d_physics_arcade"])
    parser.add_argument("--channel", default="chrome")
    parser.add_argument("--editor", help="Create project and independent package with the macOS Editor")
    parser.add_argument("--screenshot")
    parser.add_argument("--verbose", action="store_true")
    with tempfile.TemporaryDirectory(prefix="genesis-web-") as work:
        run(Path(work), parser.parse_args())
