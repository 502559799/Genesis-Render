import contextlib
import io
import json
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

import mobile_profile as profile


def window(frame=121, resumes=0, count=120, ms=2000):
    return (f"I/SDL/APP: Genesis pacing frame={frame} resumes={resumes} intervals={count} "
            f"duration_ms={ms} p95_ms=18.30 max_ms=62.00 over33=2 over50=1 thermal=unknown scale=0.75\n")


class MobileProfileTests(unittest.TestCase):
    def test_weighted_submission_rate_and_gaps(self):
        rows = profile.parse_log(["noise", window(), "Genesis profile gpu_ms=-1.00",
                                  "Genesis pressure audio_bytes=5", window(181, count=60, ms=2500),
                                  window(400, resumes=1), window(640, resumes=1)])
        summary = profile.summarize(rows, [])
        self.assertEqual(summary["window_gaps"], 1)
        self.assertEqual(summary["submit_fps"], round(420 / 8.5, 2))
        self.assertEqual(summary["over50"], 4)
        self.assertEqual(rows[1]["gpu_ms"], -1)
        self.assertIsNone(summary["pss_peak_kib"])

    def test_reject_incomplete_or_restarted_runs(self):
        with self.assertRaises(ValueError):
            profile.parse_log(["Genesis pacing frame=100"])
        for data in ([], [window(), window()], [window(400), window(150)]):
            with self.assertRaises(ValueError):
                profile.summarize(profile.parse_log(data), [])

    def test_legacy_android_unknown_temperature_and_external_power(self):
        a = profile.parse_measurements(" TOTAL  44212  30200 3", " USB powered: true\n"
                                       " Charge counter: 4005600\n temperature: 176",
                                       " Thermal Status: -2147483648")
        b = profile.parse_measurements("TOTAL PSS:  40100 TOTAL RSS: 50100",
                                       " AC powered: false\n Charge counter: 4000000", "Thermal Status: 3")
        self.assertIsNone(a["thermal_status"])
        self.assertEqual(a["battery_c"], 17.6)
        self.assertEqual(b["thermal_status"], 3)
        rows = profile.parse_log([window()])
        result = profile.summarize(rows, [a, b])
        self.assertEqual(result["pss_delta_kib"], -4112)
        self.assertIsNone(result["device_discharge_uah"])
        a["powered"] = False
        self.assertEqual(profile.summarize(rows, [a, b])["device_discharge_uah"], 5600)
        self.assertIsNone(profile.summarize(rows, [b, a])["device_discharge_uah"])

    def test_read_only_capture_stops_on_process_change(self):
        with patch("mobile_profile.subprocess.check_output", side_effect=["123", "1234.567", "456"]) as adb, \
             patch("mobile_profile.subprocess.Popen") as spawn:
            with self.assertRaisesRegex(ValueError, "process changed"):
                profile.capture("org.genesis.ioncheck", "one", 5)
            self.assertEqual([c.args[0][4] for c in adb.call_args_list], ["pidof", "date", "pidof"])
            self.assertIn("--pid=123", spawn.call_args.args[0])
            spawn.return_value.__enter__.return_value.terminate.assert_called_once()

    def test_capture_single_pid(self):
        proc = MagicMock()

        def logcat(cmd, stdout):
            self.assertIn("epoch", cmd)
            stdout.write(("  1237.567 " + window()).encode())
            return proc

        replies = ["123", "1234.567", "123", "TOTAL 200", "", "", "123", "TOTAL 202", "", "", "123"]
        with patch("mobile_profile.subprocess.check_output", side_effect=replies), \
             patch("mobile_profile.subprocess.Popen", side_effect=logcat), \
             patch("mobile_profile.time.monotonic", side_effect=[10, 10, 11, 15]):
            child = proc.__enter__.return_value
            child.wait.side_effect = subprocess.TimeoutExpired("logcat", 4)
            child.poll.return_value = None
            rows, samples = profile.capture("org.genesis.ioncheck", None, 5)
            self.assertEqual(profile.summarize(rows, samples)["pss_delta_kib"], 2)

    def test_device_timestamps_bound_the_requested_interval(self):
        lines = [f"  {timestamp} 5634 5692 " + window(121 + i * 120)
                 for i, timestamp in enumerate(["100.800", "102.800", "104.800", "106.800", "108.800"])]
        lines.append("109.000 5634 5692 I SDL/APP : Genesis profile gpu_ms=16.12")
        rows = profile.parse_log(lines, start_epoch=100., seconds=8)
        self.assertEqual([r["elapsed_s"] for r in rows], [2.8, 4.8, 6.8])
        self.assertEqual(profile.summarize(rows, [])["covered_seconds"], 6)
        with self.assertRaisesRegex(ValueError, "epoch timestamp"):
            profile.parse_log([window()], start_epoch=100., seconds=8)

    def test_offline_never_overwrites(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()), \
             contextlib.redirect_stderr(io.StringIO()):
            log = Path(tmp) / "ios.log"
            log.write_text(window(), encoding="utf-8")
            output = Path(tmp) / "report.json"
            args = SimpleNamespace(log=log, output=output, app_id=None, device=None)
            self.assertEqual(profile.run(args), 0)
            self.assertEqual(json.loads(output.read_text())["summary"]["submit_fps"], 60)
            self.assertEqual(profile.run(args), 1)


if __name__ == "__main__":
    unittest.main()
