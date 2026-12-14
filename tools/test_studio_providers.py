"""Offline Studio pricing and MCP contracts. No configuration, CLI or network access."""

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from PIL import Image

if __package__:
    from .genesis_mcp_server import GenesisMcpServer, TOOLS, asset_hub as hub
else:
    from genesis_mcp_server import GenesisMcpServer, TOOLS, asset_hub as hub
import studio_providers as providers


PRIVATE = "private-response"
ART = "gpt-image-2.image_gen"
MODEL = "tripo3d.model_gen"
RIG = "tripo3d.rigging"
SPRITE = dict(kind="sprite", path="textures/hero.png", prompt="cloud courier", frames=4)
SCENE = dict(kind="background", path="textures/port.png", prompt="icy port")
ACTOR = dict(kind="model", path="models/hero.glb", prompt="courier", rig=True, image=SPRITE["path"])


def reply(stdout="", status=0, stderr=""):
    return subprocess.CompletedProcess([], status, stdout, stderr)


class OfflineTest(unittest.TestCase):
    def mock(self, patcher):
        self.addCleanup(patcher.stop)
        return patcher.start()

    def setUp(self):
        self.config = {kind: dict(cmd=["mock-cli", PRIVATE]) for kind in ("image", "3d")}
        self.load = self.mock(patch.object(hub, "_load_external_provider_cfg", side_effect=self.config.get))
        self.run = self.mock(patch.object(subprocess, "run"))
        network = self.mock(patch("urllib.request.urlopen"))
        self.addCleanup(network.assert_not_called)


class ProviderQuoteTest(OfflineTest):
    def setUp(self):
        super().setUp()
        self.available = 100
        self.version = "1.2"
        self.prices = {ART: 5, "other.image_gen": 4, MODEL: 22, RIG: 8, "other.audio_gen": 2}
        self.run.side_effect = self.inspect

    def inspect(self, argv, **kwargs):
        self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
        self.assertGreater(kwargs["timeout"], 0)
        if argv[-1] == "quota":
            return reply(json.dumps(dict(ok=True, available=self.available, raw=PRIVATE)))
        self.assertEqual(argv[-1], "capabilities")
        return reply("\n".join(f"{name:<34} v{self.version:<6} {str(cost):>4} credits  {PRIVATE}"
                               for name, cost in self.prices.items()))

    def test_describe_both_uses_only_protocol_fields_and_deduplicates(self):
        self.config["image"].update(max_credits=7)
        self.config["3d"].update(max_credits=999)
        text = providers.describe()
        self.assertEqual([c.args[0][-1] for c in self.run.call_args_list], ["quota", "capabilities"])
        for expected in ("Image CLI", "3D CLI", "limit 7", "limit 100", "available: 100", "shared",
                         f"{ART}: 5", "other.image_gen: 4", f"{MODEL}: 22", f"{RIG}: 8"):
            self.assertIn(expected, text)
        for private in (PRIVATE, "mock-cli", "audio_gen"):
            self.assertNotIn(private, text)

    def test_quote_shared_account_prices_caps_and_json(self):
        plan = providers.quote([SPRITE, SCENE, ACTOR])
        self.assertEqual(plan["calls"], {
            SPRITE["path"]: dict(capability=ART, max_credits=5),
            SCENE["path"]: dict(capability=ART, max_credits=5),
            ACTOR["path"]: dict(capability=MODEL, max_credits=22),
        })
        for value in (*plan["calls"], ART, MODEL, RIG, "2 x 22", "Total quote: 40", "spending cap: 54",
                      "available: 100", "planned: 40"):
            self.assertIn(value, plan["text"])
        self.assertRegex(plan["fingerprint"], r"^[a-f0-9]{64}$")
        self.assertNotIn(PRIVATE, json.dumps(plan, allow_nan=False))
        self.assertNotIn("courier", plan["text"])
        self.assertEqual(self.run.call_count, 2)

    def test_shared_quota_includes_rig_and_is_not_shared_between_commands(self):
        self.available = 34  # Enough for either route alone, but not both.
        with self.assertRaisesRegex(ValueError, "Insufficient"):
            providers.quote([SPRITE, ACTOR])
        self.assertEqual(self.run.call_count, 2)
        self.config["image"]["cmd"] = ["second-cli"]
        self.run.reset_mock()
        text = providers.quote([SPRITE, ACTOR])["text"]
        self.assertIn("Image CLI available: 34", text)
        self.assertIn("3D CLI available: 34", text)
        self.assertIn("exceeds this balance by 10 credits", text)
        self.assertEqual(self.run.call_count, 4)

    def test_fingerprint_tracks_settings_not_balance_order_or_prompt(self):
        def digest(items):
            return providers.quote(items)["fingerprint"]

        initial = digest([SPRITE, ACTOR])
        self.available = 90
        self.prices = dict(reversed(list(self.prices.items())))
        self.prices["other.audio_gen"] = 12
        self.assertEqual(initial, digest([ACTOR, dict(SPRITE, prompt="different")]))
        with patch.object(self, "version", "1.3"):
            self.assertNotEqual(initial, digest([SPRITE, ACTOR]))
        for change in (dict(cmd=["other-cli"]), dict(capability="other.image_gen"), dict(max_credits=11)):
            with patch.dict(self.config["image"], change):
                self.assertNotEqual(initial, digest([SPRITE, ACTOR]))
        self.prices[RIG] = 9
        self.assertNotEqual(initial, digest([SPRITE, ACTOR]))

    def test_highest_job_price_and_unknown_price(self):
        self.prices[RIG] = 27
        plan = providers.quote([ACTOR])
        self.assertEqual(plan["calls"][ACTOR["path"]]["max_credits"], 27)
        self.assertIn("quote 49; spending cap 54", plan["text"])
        self.config["3d"]["max_credits"] = 26
        with self.assertRaisesRegex(ValueError, "limit"):
            providers.quote([ACTOR])
        self.prices[RIG] = "?"
        plan = providers.quote([ACTOR])
        self.assertEqual(plan["calls"][ACTOR["path"]]["max_credits"], 26)
        self.assertIn("estimate 48; spending cap 52", plan["text"])
        self.assertEqual({tuple(c.args[0]) for c in self.run.call_args_list},
                         {("mock-cli", PRIVATE, action) for action in ("quota", "capabilities")})
        self.load.assert_called_with("3d")

    def test_unsupported_queries_use_explicit_limits_not_generation(self):
        diagnostic = f"usage: cli {{login,gen-image,gen-3d}}\nargument cmd: invalid choice: {PRIVATE}"
        self.run.side_effect = lambda *a, **kw: reply("", 2, diagnostic)
        self.config["image"].update(max_credits=999)
        self.config["3d"].update(max_credits=32, capability="custom")
        plan = providers.quote([SPRITE, ACTOR])
        self.assertEqual(plan["calls"][SPRITE["path"]], dict(capability="", max_credits=30))
        self.assertEqual(plan["calls"][ACTOR["path"]], dict(capability="custom", max_credits=32))
        self.assertIn("available: unknown", plan["text"])
        self.assertIn("Total estimate: 94 credits; spending cap: 94", plan["text"])
        self.assertNotIn(PRIVATE, json.dumps(plan))
        self.assertEqual(self.run.call_count, 2)

    def test_partial_support_still_enforces_known_limits(self):
        self.config["image"]["max_credits"] = 7
        self.run.side_effect = [reply('{"available":6}'), reply("", 2, "unsupported command: capabilities")]
        with self.assertRaisesRegex(ValueError, "Insufficient"):
            providers.quote([SPRITE])
        self.run.side_effect = [reply("", 1, "unknown command: quota"), reply(f"{ART} v1 8 credits")]
        with self.assertRaisesRegex(ValueError, "limit"):
            providers.quote([SPRITE])

    def test_failed_probes_never_return_raw_errors_or_enable_fallback(self):
        for failure, phrase in (
            (subprocess.TimeoutExpired([PRIVATE], 15), "timed out"),
            (reply("", 1, f"CLI not logged in {PRIVATE}"), "Sign in"),
            (reply(json.dumps(dict(ok=False, error="HTTP 403 " + PRIVATE))), "Sign in"),
            (reply("", 1, "gateway: " + PRIVATE), "Check"),
            (reply('{"available":true}'), "Check"),
            (reply("{" + PRIVATE), "Check"),
        ):
            with self.subTest(phrase=phrase):
                self.run.side_effect = [failure, failure]
                text = providers.describe()
                self.assertIn(phrase, text)
                with self.assertRaisesRegex(ValueError, phrase) as caught:
                    providers.quote([ACTOR])
                self.assertNotIn(PRIVATE, text + str(caught.exception))
        self.run.side_effect = [reply('{"available":43}'), reply("", 1, "not logged in " + PRIVATE)]
        with self.assertRaisesRegex(ValueError, "Sign in"):
            providers.quote([SPRITE])

    def test_no_config_bad_limit_unavailable_or_unaffordable_model(self):
        for cfg in (None, {}, dict(cmd=[]), dict(cmd=["x"], max_credits=False),
                    dict(cmd=["x"], max_credits=0), dict(cmd=["x"], capability="bad\n" + PRIVATE)):
            with patch.dict(self.config, image=cfg), self.assertRaises(ValueError):
                providers.quote([SPRITE])
        self.run.assert_not_called()
        del self.config["image"]
        text = providers.describe()
        self.assertIn("Image CLI: Not configured", text)
        self.assertIn(MODEL, text)
        self.assertNotIn("shared", text)
        self.prices[MODEL] = 101
        with self.assertRaisesRegex(ValueError, "limit"):
            providers.quote([ACTOR])
        del self.prices[MODEL]
        with self.assertRaisesRegex(ValueError, "unavailable"):
            providers.quote([ACTOR])

    def test_invalid_input_before_provider_discovery(self):
        for jobs in ([SPRITE, SPRITE], [dict(SPRITE, kind="audio")], [dict(SPRITE, rig=True)],
                     [dict(ACTOR, rig="true")], [dict(ACTOR, image="../private")], [dict(SPRITE, path="/root")]):
            with self.assertRaises(ValueError):
                providers.quote(jobs)
        self.load.assert_not_called()
        self.run.assert_not_called()


class ProviderGenerationTest(OfflineTest):
    def setUp(self):
        super().setUp()
        self.server = GenesisMcpServer()
        self.addCleanup(self.server.shutdown)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.mock(patch.dict(os.environ, GENESIS_IMAGE_API_URL="https://invalid", GENESIS_IMAGE_API_KEY="dummy",
                             GENESIS_3D_API_URL="https://invalid", GENESIS_3D_API_KEY="dummy"))

    def generate(self, kind, **options):
        if kind == "image":
            name = "genesis_generate_image"
            args = dict(out_path=str(self.root / "out.png"), width=128, height=64, frames=2, remove_bg=False)
        else:
            name = "genesis_generate_3d_asset"
            args = dict(out_glb=str(self.root / "out.glb"))
        return self.server.call_tool(name, dict(args, prompt="courier", provider="external", **options))

    def success(self, argv, **kwargs):
        path = Path(argv[argv.index("--out") + 1])
        if "gen-image" in argv:
            Image.new("RGBA", (128, 64), "blue").save(path)
        else:
            path.write_bytes(b"mock GLB")
            path.with_suffix(".aistudio.json").write_text(PRIVATE)
        return reply(json.dumps(dict(ok=True, rigged="--rig" in argv, path=PRIVATE, provider=PRIVATE,
                                     raw=PRIVATE, task_id=PRIVATE, credits_quoted=7)))

    def test_rig_schema_reference_flags_result_and_sidecars(self):
        schema = next(t["inputSchema"] for t in TOOLS if t["name"] == "genesis_generate_3d_asset")
        self.assertIs(schema["properties"]["auto_rig"]["default"], False)
        self.assertEqual(schema["properties"]["auto_rig"]["type"], "boolean")
        reference = self.root / "ref.png"
        Image.new("RGB", (8, 8)).save(reference)
        self.config["3d"].update(max_credits=40, capability="other")
        self.run.side_effect = self.success
        result = self.generate("3d", auto_rig=True, image_path=str(reference), max_credits=22,
                               project_id=3, capability=MODEL, project_dir=str(self.root))
        self.assertTrue(result["ok"])
        self.assertTrue(result["rigged"])
        self.assertEqual(result["provider"], "external")
        self.assertNotIn(PRIVATE, json.dumps(result))
        self.assertNotIn(PRIVATE, json.dumps(hub.list_project_assets(self.root)))
        self.assertEqual((self.root / "out.glb").read_bytes(), b"mock GLB")
        self.assertFalse(list(self.root.rglob("*.aistudio.json")))
        self.run.assert_called_once()
        argv = self.run.call_args.args[0]
        self.assertIn("gen-3d", argv)
        self.assertEqual(argv.count("--rig"), 1)
        for flag, expected in (("--image", str(reference)), ("--max-credits", "22"),
                               ("--project", "3"), ("--capability", MODEL)):
            self.assertEqual(argv[argv.index(flag) + 1], expected)

    def test_cli_limits_cannot_be_relaxed_by_caller_or_config(self):
        self.run.side_effect = self.success
        for kind, hard in (("image", 30), ("3d", 100)):
            for configured, requested, expected in ((7, 40, 7), (10, 4, 4), (999, 500, hard)):
                self.config[kind]["max_credits"] = configured
                self.assertTrue(self.generate(kind, max_credits=requested)["ok"])
                argv = self.run.call_args.args[0]
                self.assertNotIn("--rig", argv)
                self.assertEqual(argv[argv.index("--max-credits") + 1], str(expected))

    def test_invalid_or_missing_config_never_calls_cli_or_http(self):
        for kind in ("image", "3d"):
            for bad in (0, -1, True, None, 3.5, "7"):
                self.assertEqual(self.generate(kind, max_credits=bad)["error_code"], "budget")
            self.config[kind]["max_credits"] = False
            self.assertEqual(self.generate(kind)["error_code"], "budget")
            del self.config[kind]
            self.assertEqual(self.generate(kind)["error_code"], "not_configured")
        self.assertFalse(self.generate("3d", auto_rig="false")["ok"])
        self.run.assert_not_called()

    def test_both_generators_classify_private_errors_once(self):
        for kind in ("image", "3d"):
            for failure, expected in (
                (subprocess.TimeoutExpired([PRIVATE], 10), "cli_timeout"),
                (reply("", 1, f"provider timed out: {PRIVATE}"), "timeout"),
                (reply("", 1, "not logged in: " + PRIVATE), "auth"),
                (reply("", 1, "Insufficient credits " + PRIVATE), "quota"),
                (reply("", 1, "Live quote exceeds max_credits " + PRIVATE), "budget"),
                (reply(json.dumps(dict(ok=False, error=PRIVATE, error_code="auth"))), "auth"),
                (reply(json.dumps(dict(ok=False, error=PRIVATE, error_code=PRIVATE))), "provider"),
                (reply(json.dumps(dict(ok=True, fallback=True, provider=PRIVATE))), "provider"),
            ):
                with self.subTest(kind=kind, code=expected):
                    self.run.side_effect = [failure]
                    result = self.generate(kind)
                    self.run.assert_called_once()
                    self.run.reset_mock()
                    self.assertFalse(result["ok"])
                    self.assertEqual(result["error_code"], expected)
                    self.assertNotIn(PRIVATE, json.dumps(result))
                    self.assertNotIn(PRIVATE, providers.failure_message(dict(result, error=PRIVATE)))
        for result in (None, {}, {"error_code": []}, {"error_code": PRIVATE, "error": PRIVATE}):
            self.assertNotIn(PRIVATE, providers.failure_message(result))

    def test_rig_warning_is_a_failed_job_not_a_second_call(self):
        self.run.return_value = reply(json.dumps(dict(ok=True, rig_warning="Insufficient credits " + PRIVATE)))
        result = self.generate("3d", auto_rig=True)
        self.assertEqual(result["error_code"], "quota")
        self.assertNotIn(PRIVATE, json.dumps(result))
        self.assertFalse((self.root / "out.glb").exists())
        self.run.assert_called_once()

    def test_invalid_png_and_layout_have_different_advice(self):
        def square(argv, **kwargs):
            Image.new("RGB", (128, 128)).save(argv[argv.index("--out") + 1])
            return reply('{"ok":true}')

        self.run.return_value = reply('{"ok":true}')
        missing = self.generate("image")
        self.run.side_effect = square
        layout = self.generate("image")
        self.assertEqual(missing["error_code"], "invalid_png")
        self.assertEqual(layout["error_code"], "sheet_layout")
        self.assertNotEqual(providers.failure_message(missing), providers.failure_message(layout))
        self.assertFalse((self.root / "out.png").exists())


if __name__ == "__main__":
    unittest.main()
