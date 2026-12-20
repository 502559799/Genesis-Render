"""Read Genesis pacing logs, optionally alongside read-only Android device measurements."""
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time


def parse_measurements(memory, battery, thermal):
    def number(pattern, text):
        match = re.search(pattern, text, re.MULTILINE)
        return int(match[1]) if match else None

    temp = number(r"^\s*temperature:\s*(-?\d+)", battery)
    status = number(r"^\s*Thermal Status:\s*(-?\d+)", thermal)
    power = re.findall(r"^\s*\w+ powered:\s*(true|false)", battery, re.MULTILINE)
    charge = number(r"^\s*Charge counter:\s*(-?\d+)", battery)
    return {
        "pss_kib": number(r"^\s*TOTAL(?: PSS:)?\s+(\d+)", memory),
        "battery_c": temp / 10 if temp is not None else None,
        "charge_uah": charge if charge is not None and charge > 0 else None,
        "powered": ("true" in power) if power else None,
        "thermal_status": status if status is not None and 0 <= status <= 6 else None,
    }


def parse_log(lines, *, start_epoch=None, seconds=None):
    rows = []
    for line in lines:
        match = re.search(r"Genesis (pacing|pressure|profile) (.*)", line)
        if not match:
            continue
        row = {"kind": match[1]}
        if start_epoch is not None:
            # The last dumpsys/PID checks can take seconds. Keep the device
            # log clock independent of that host-side collection overhead.
            timestamp = re.match(r"\s*(\d+\.\d+)\s", line)
            if not timestamp:
                raise ValueError("Missing Android logcat epoch timestamp")
            elapsed = round(float(timestamp[1]) - start_epoch, 3)
            if elapsed < 0 or elapsed > seconds:
                continue
            row["elapsed_s"] = elapsed
        for key, value in re.findall(r"(\w+)=([^\s]+)", match[2]):
            if re.fullmatch(r"-?\d+", value):
                row[key] = int(value)
            elif re.fullmatch(r"-?\d+\.\d+", value):
                row[key] = float(value)
            elif key in ("thermal", "source", "scene", "output"):
                row[key] = value
        if row["kind"] == "pacing":
            required = ("frame", "resumes", "intervals", "duration_ms", "over33", "over50", "p95_ms", "max_ms")
            if any(key not in row or not math.isfinite(row[key]) or row[key] < 0 for key in required):
                raise ValueError("Incomplete pacing window; check for truncated logs")
            if not (row["duration_ms"] and row["intervals"] and
                    row["over50"] <= row["over33"] <= row["intervals"] <= row["frame"]):
                raise ValueError("Inconsistent pacing window")
            if start_epoch is not None and row["elapsed_s"] * 1000 < row["duration_ms"]:
                continue  # first interval group straddles the requested start
        rows.append(row)
    return rows


def summarize(rows, samples):
    windows = [r for r in rows if r["kind"] == "pacing"]
    if not windows:
        raise ValueError("No Genesis pacing windows. Use a --profile build and keep it in the foreground.")
    gaps = 0
    for a, b in zip(windows, windows[1:]):
        if b["frame"] <= a["frame"] or b["resumes"] < a["resumes"]:
            raise ValueError("Overlapping logs or process restart; record one run at a time")
        if b["resumes"] == a["resumes"] and b["frame"] - a["frame"] != b["intervals"]:
            gaps += 1
    count = sum(w["intervals"] for w in windows)
    ms = sum(w["duration_ms"] for w in windows)
    pss = [s["pss_kib"] for s in samples if s["pss_kib"] is not None]
    discharge = None
    if len(samples) >= 2 and all(s["powered"] is False and s["charge_uah"] is not None for s in samples):
        charges = [s["charge_uah"] for s in samples]
        if all(a >= b for a, b in zip(charges, charges[1:])):
            discharge = charges[0] - charges[-1]
    return {
        "windows": len(windows), "window_gaps": gaps, "intervals": count,
        "covered_seconds": round(ms / 1000, 3), "submit_fps": round(1000 * count / ms, 2),
        "worst_window_p95_ms": max(w["p95_ms"] for w in windows),
        "max_ms": max(w["max_ms"] for w in windows),
        "over33": sum(w["over33"] for w in windows), "over50": sum(w["over50"] for w in windows),
        "pss_peak_kib": max(pss, default=None),
        "pss_delta_kib": pss[-1] - pss[0] if len(pss) > 1 else None,
        "device_discharge_uah": discharge,
    }


def capture(app_id, device, seconds):
    if not re.fullmatch(r"[a-zA-Z][a-zA-Z0-9]*(?:\.[a-zA-Z][a-zA-Z0-9]*)+", app_id):
        raise ValueError("Invalid Android application ID")
    if not 5 <= seconds <= 86400:
        raise ValueError("--seconds must be between 5 and 86400")
    sdk = os.getenv("ANDROID_SDK_ROOT") or os.getenv("ANDROID_HOME") or "~/Library/Android/sdk"
    adb = [shutil.which("adb") or str(Path(sdk).expanduser() / "platform-tools/adb")]
    if device:
        adb.extend(["-s", device])

    def shell(*args):
        return subprocess.check_output([*adb, "shell", *args], text=True, timeout=15).strip()

    def dumpsys(*args):
        try:
            return shell("dumpsys", *args)
        except subprocess.CalledProcessError:
            # Older Android releases and some OEM images omit thermalservice.
            # Missing counters are nullable; the PID is still checked separately.
            return ""

    def process():
        try:
            pid = shell("pidof", app_id)
        except subprocess.CalledProcessError as exc:
            raise ValueError(f"Cannot find {app_id}; check adb and start the game manually") from exc
        if not re.fullmatch(r"[0-9]+", pid):
            raise ValueError("Expected one running game process")
        return pid

    pid = process()
    since = shell("date", "+%s.%3N")
    if not re.fullmatch(r"\d+\.\d+", since):
        raise ValueError("Cannot determine device log start time")
    samples = []
    start = time.monotonic()
    with tempfile.TemporaryFile() as stream:
        cmd = [*adb, "logcat", "-v", "epoch", "--pid=" + pid, "-T", since, "-s", "SDL/APP:I"]
        with subprocess.Popen(cmd, stdout=stream) as proc:
            try:
                while True:
                    if process() != pid:
                        raise ValueError("Game process changed during capture")
                    elapsed = time.monotonic() - start
                    sample = parse_measurements(dumpsys("meminfo", pid), dumpsys("battery"), dumpsys("thermalservice"))
                    samples.append(dict(sample, elapsed_s=round(elapsed, 2)))
                    if elapsed >= seconds:
                        break
                    try:
                        proc.wait(timeout=max(0, min(seconds, elapsed + 30) - (time.monotonic() - start)))
                        raise ValueError("Android log stream stopped unexpectedly")
                    except subprocess.TimeoutExpired:
                        pass
                if proc.poll() is not None or process() != pid:
                    raise ValueError("Game or log stream stopped during capture")
            finally:
                proc.terminate()
        stream.seek(0)
        rows = parse_log((line.decode(errors="replace") for line in stream),
                         start_epoch=float(since), seconds=seconds)
        return rows, samples


def run(args):
    try:
        if args.log:
            if args.device:
                raise ValueError("--device requires --app-id")
            with Path(args.log).open(encoding="utf-8", errors="replace") as stream:
                rows, samples = parse_log(stream), []
        else:
            rows, samples = capture(args.app_id, args.device, args.seconds)
        summary = summarize(rows, samples)
        report = {"app_id": args.app_id, "summary": summary, "measurements": samples, "events": rows}
        if args.output:
            with Path(args.output).open("x", encoding="utf-8") as out:
                json.dump(report, out, indent=2)
        print(json.dumps(summary if args.output else report, indent=2))
        return 0
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f"Mobile profiling failed: {exc}", file=sys.stderr)
        return 1
