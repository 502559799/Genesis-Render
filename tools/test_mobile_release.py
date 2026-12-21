"""Offline checks for signing policy and publication, without keys, devices or native SDKs."""
import datetime
import hashlib
import json
import os
import plistlib
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import mobile_release as release


class SigningTest(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name).resolve()
        self.config = self.root / "config.local.json"
        self.project = self.root / "game"
        self.project.mkdir()
        (self.project / "genesis.project.json").write_text("{}")
        self.args = SimpleNamespace(format="ipa", platform="ios", install=False, profile=False,
                                    signing_config=str(self.config), version="1.0", build_number=1,
                                    app_id="org.example.myapp")
        self.profile = {
            "ExpirationDate": datetime.datetime(2099, 1, 1),
            "Platform": ["iOS"], "DeveloperCertificates": [b"fixture"],
            "TeamIdentifier": ["TEAM"], "ApplicationIdentifierPrefix": ["PREFIX"],
            "Entitlements": {"application-identifier": "PREFIX.org.example.*",
                             "com.apple.developer.team-identifier": "TEAM",
                             "beta-reports-active": True, "aps-environment": "production"}
        }
        self.identity = hashlib.sha1(b"fixture").hexdigest()
        scope = patch.dict(os.environ)
        scope.start()
        self.addCleanup(scope.stop)

    def check(self):
        return release.check_profile(self.profile, self.args.app_id, self.identity)

    def test_entitlements_are_scoped_to_the_game(self):
        ent, method = self.check()
        self.assertEqual(method, "app-store")
        self.assertEqual(ent["application-identifier"], "PREFIX.org.example.myapp")
        self.assertNotIn("aps-environment", ent)
        self.assertFalse(ent["get-task-allow"])
        self.profile["ProvisionedDevices"] = ["fixture"]
        self.assertEqual(self.check()[1], "ad-hoc")

    def test_mismatch_expiry_and_development_profile(self):
        for override in ({"Platform": ["tvOS"]}, {"TeamIdentifier": ["OTHER"]},
                         {"DeveloperCertificates": [b"other"]}, {"ApplicationIdentifierPrefix": ["OTHER"]},
                         {"ExpirationDate": datetime.datetime(2000, 1, 1)}):
            with patch.dict(self.profile, override), self.assertRaises(ValueError):
                self.check()
        with patch.dict(self.profile["Entitlements"], {"get-task-allow": True}), self.assertRaises(ValueError):
            self.check()
        self.args.app_id = "org.example2.myapp"
        with self.assertRaisesRegex(ValueError, "app-id"):
            self.check()

    def test_ipa_preflight_checks_explicit_keychain_identity(self):
        path = self.root / "app.mobileprovision"
        path.write_bytes(b"profile")
        self.config.write_text(json.dumps({"identity": self.identity, "provisioning_profile": str(path)}))
        with patch("subprocess.check_output", side_effect=[plistlib.dumps(self.profile),
                   f'1) {self.identity} "Apple Distribution: Fixture"']) as call:
            config = release.release_options(self.args, self.project)
            self.assertEqual(config["method"], "app-store")
            self.assertEqual(call.call_args_list[0].kwargs["input"], config["profile_bytes"])
        with patch("subprocess.check_output", side_effect=[plistlib.dumps(self.profile), ""]), \
                self.assertRaisesRegex(ValueError, "keychain"):
            release.release_options(self.args, self.project)

    def test_release_requires_explicit_matching_platform_and_metadata(self):
        for field, value in (("install", True), ("profile", True), ("platform", "ios-simulator"),
                             ("app_id", None), ("version", "../bad"), ("build_number", 0),
                             ("build_number", 10000), ("signing_config", ""), ("format", None)):
            with patch.object(self.args, field, value), self.assertRaises(ValueError):
                release.release_options(self.args, self.project)

    def test_aab_no_debug_or_embedded_keys_no_plaintext_config(self):
        self.args.platform, self.args.format = "android", "aab"
        key = self.root / "upload.jks"
        key.touch()
        base = {"keystore": str(key), "alias": "upload"}
        for extra in ({"alias": "genesisdebug"}, {"password": "forbidden"},
                      {"keystore": str(self.project / "genesis.project.json")}):
            self.config.write_text(json.dumps({**base, **extra}))
            with self.assertRaises(ValueError):
                release.release_options(self.args, self.project)
        self.config.write_text(json.dumps({**base, "bundletool": str(key)}))
        os.environ[release.STORE_PASSWORD] = "dummy-value"
        with patch("subprocess.run") as tool:
            tool.return_value.returncode = 0
            release.release_options(self.args, self.project)
            self.assertNotIn("dummy-value", str(tool.call_args.args))
            self.assertNotIn(release.STORE_PASSWORD, os.environ)

    def test_failure_does_not_replace_existing_product(self):
        source = self.root / "test.aab"
        source.write_bytes(b"original")
        out = release.publish(source, self.root, vars(self.args))
        with patch("shutil.copyfile", side_effect=OSError("full")), self.assertRaises(OSError):
            release.publish(source, self.root, vars(self.args))
        self.assertEqual(out.read_bytes(), b"original")


if __name__ == "__main__":
    unittest.main()
