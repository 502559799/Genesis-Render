"""Opt-in regression for the installed Genesis Host example. Requires an unlocked test device."""
import argparse
import re
import subprocess
import time


def check(device, app, marker, return_via):
    def adb(*args):
        return subprocess.check_output(["adb", "-s", device, *args], timeout=30, text=True).strip()

    def wait_for(description, probe):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            result = probe()
            if result:
                return result
            time.sleep(0.4)
        raise RuntimeError(f"Timed out waiting for {description}")

    def focused(activity):
        focus = adb("shell", "dumpsys window | grep mCurrentFocus || true")
        return app + "/" + activity in focus or (activity.startswith(app + ".") and
                                                  app + "/" + activity[len(app):] in focus)

    def pid(name):
        return adb("shell", "pidof " + name + " || true")

    history = {}

    def log():
        output = adb("logcat", "-d", "-v", "epoch", "--pid=" + player, "-s", "SDL/APP", "SDL", "AndroidRuntime", "libc")
        for line in output.splitlines():
            if re.search(r"Fatal signal|FATAL EXCEPTION|Genesis startup failed|Could not recreate Android|"
                         r"Android only supports one window|CORECHECK FAIL", line):
                raise RuntimeError(line)
            history[line] = None
        return "\n".join(history)

    main = "org.genesis.aarhost.MainActivity"
    activity = "org.genesis.player.GenesisActivity"

    def check_relaunch(label, *intent):
        # The original regression needs a *live*, covered SDL window. A normal
        # Back followed by a second cold start cannot exercise this path.
        if not focused(activity):
            raise RuntimeError("Player lost focus before " + label)
        before = log()
        adb("shell", "am", "start", "-W", "-a", "android.intent.action.MAIN",
            "-c", "android.intent.category.HOME")
        wait_for("player suspension", lambda: log().count("Genesis suspended") > before.count("Genesis suspended"))
        adb("shell", "am", "start", "-W", "-n", app + "/" + main, *intent)
        wait_for(label + " resume", lambda: log().count("Genesis resumed") > before.count("Genesis resumed"))
        wait_for("existing player focus", lambda: focused(activity))
        after = log()
        if (pid(app) != host or pid(app + ":genesis") != player
                or after.count("Running main function SDL_main") != before.count("Running main function SDL_main")
                or after.count("Finished main function") != before.count("Finished main function")):
            raise RuntimeError("Player restarted during " + label)
        print(f"{label} resumed the existing player", flush=True)

    # Start with fresh logs for the two processes, without clearing device logs or app data.
    adb("shell", "am", "force-stop", app)
    for n in (1, 2):
        adb("shell", "am", "start", "-W", "--activity-clear-top", "-n", app + "/" + main, "--ez", "play", "true")
        wait_for("player focus (dismiss the Android full-screen hint if shown)", lambda: focused(activity))
        if n == 1:
            host, player = pid(app), pid(app + ":genesis")
            if not host.isdigit() or not player.isdigit() or host == player:
                raise RuntimeError("Expected separate host and player processes")
        wait_for("Vulkan startup", lambda: log().count("Genesis ready: Vulkan") >= n)
        if marker:
            wait_for(marker, lambda: log().count(marker) >= n)
        if n == 1:
            # First open via the launcher icon, then launch from a new host
            # screen. The sample's play extra clicks the real button in onCreate.
            check_relaunch("Launcher", "-a", "android.intent.action.MAIN", "-c",
                           "android.intent.category.LAUNCHER", "-f", "0x10200000")
            check_relaunch("Host button", "-a", "android.intent.action.VIEW", "--ez", "play", "true")
        if not focused(activity):
            raise RuntimeError("Player lost focus before return to host")
        if return_via == "host":
            adb("shell", "am", "start", "-W", "--activity-clear-top", "--activity-single-top",
                "-n", app + "/" + main)
        elif return_via == "manual":
            print(f"Round {n}: press Back on the test device within 30 seconds", flush=True)
        else:
            adb("shell", "input", "keyevent", "KEYCODE_BACK")
        wait_for("return to host", lambda: focused(main))
        # A visible host alone can hide a crash in the private SDL process.
        wait_for("clean SDL shutdown", lambda: log().count("Finished main function") >= n)
        if pid(app) != host or pid(app + ":genesis") != player:
            raise RuntimeError("Host or player process changed during the test")
        print(f"Round {n} passed, return={return_via} host={host} player={player}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", required=True, help="ADB serial of a dedicated test device")
    parser.add_argument("--app", choices=("org.genesis.aarhost", "org.genesis.aarhost.generic"),
                        default="org.genesis.aarhost")
    parser.add_argument("--expect", help="Additional player log marker to wait for on each launch")
    parser.add_argument("--return-via", choices=("back", "manual", "host"), default="back",
                        help="ADB Back, physical Back, or bring the host to the top of its activity stack")
    options = parser.parse_args()
    check(options.device, options.app, options.expect, options.return_via)
