"""Verify the actual presented window against each scene's offscreen capture."""
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops, ImageStat

ROOT = Path(__file__).resolve().parents[1]
PLAYFIELD = (80, 110, 880, 490)


def client_image(path):
    with Image.open(path) as image:
        width, height = image.size
        # macOS includes window chrome above the 16:9 SDL client area.
        client = image.crop((0, height - round(width * 9 / 16), width, height))
        return client.convert("RGB").resize((960, 540), Image.Resampling.LANCZOS).crop(PLAYFIELD)


def verify_window(demo, out, lookup, backend, scene):
    stem = f"{backend}-{scene}"
    with Image.open(out / f"{stem}.png") as ref:
        reference = ref.convert("RGB").crop(PLAYFIELD)
    args = ["--scene", scene] if scene == "hybrid_rt" else ["--package", f"assets/packages/{scene}.gpkg"]
    dest = out / "windows" / f"{stem}.png"
    dest.unlink(missing_ok=True)  # A previous successful capture cannot validate this run.
    log = dest.with_suffix(".log")
    with tempfile.TemporaryDirectory() as tmp, log.open("w") as stream:
        shot = Path(tmp) / "window.png"
        command = [demo, "--backend", backend, *args, "--width", "960", "--height", "540", "--no-ui"]
        proc = subprocess.Popen(command, cwd=ROOT, stdout=stream, stderr=stream)
        try:
            deadline = time.monotonic() + 15
            while proc.poll() is None and time.monotonic() < deadline:
                time.sleep(0.35)
                window = subprocess.run([lookup, str(proc.pid)], capture_output=True, text=True)
                if window.returncode:
                    continue
                capture = subprocess.run(["screencapture", "-x", "-o", "-l", window.stdout.strip(), shot],
                                         capture_output=True)
                if capture.returncode:
                    continue
                client = client_image(shot)
                error = sum(ImageStat.Stat(ImageChops.difference(client, reference)).mean) / 3
                if max(ImageStat.Stat(client).stddev) > 12 and error < 12:
                    dest.write_bytes(shot.read_bytes())
                    print(f"{stem}: presented, mean RGB difference {error:.3f}/255", flush=True)
                    return
            raise RuntimeError(f"{stem}: no matching presented frame. Check {log}, unlock the desktop, "
                               "and allow window capture for the terminal running this check.")
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()


if __name__ == "__main__":
    demo, out = (Path(arg).resolve() for arg in sys.argv[1:])
    (out / "windows").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        lookup = Path(tmp) / "window-id"
        subprocess.run(["clang", "-fobjc-arc", ROOT / "scripts/macos_window_id.m", "-framework", "Foundation",
                        "-framework", "CoreGraphics", "-o", lookup], check=True)
        for backend in ("gl", "vulkan", "metal", "webgpu"):
            for scene in ("hybrid_rt", "flappy_bird", "gomoku"):
                verify_window(demo, out, lookup, backend, scene)
