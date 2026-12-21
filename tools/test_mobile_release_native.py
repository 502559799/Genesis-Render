"""Opt-in native checks. Temporary Android identity; no access to Apple developer keys."""
import argparse
import json
import os
import plistlib
import secrets
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

import mobile_release as release
from mobile_assets import prepare_package


ROOT = Path(__file__).resolve().parents[1]
APP_ID = "org.genesis.releasecheck"


def check_android(args, tmp, icon):
    keystore = tmp / "temporary upload.p12"
    alias = "testonly"
    env = dict(os.environ)
    env.pop(release.KEY_PASSWORD, None)
    env[release.STORE_PASSWORD] = secrets.token_hex(20)
    subprocess.run(["keytool", "-genkeypair", "-storetype", "PKCS12", "-keystore", keystore,
                    "-alias", alias, "-keyalg", "RSA", "-keysize", "2048", "-validity", "3",
                    "-storepass:env", release.STORE_PASSWORD, "-dname", "CN=Genesis Local Test Only"],
                   env=env, check=True)
    config = tmp / "signing.local.json"
    config.write_text(json.dumps({"keystore": str(keystore), "alias": alias, "bundletool": str(args.bundletool.resolve())}))
    cmd = [sys.executable, "-B", ROOT / "tools/genesis_cli.py", "export-mobile", args.game,
           "--platform", "android", "--format", "aab", "--app-id", APP_ID, "--version", "1.2.3",
           "--build-number", "42", "--signing-config", config, "-o", args.output]
    if not args.no_icon:
        cmd.extend(["--icon", icon])
    check = json.loads(subprocess.check_output([*cmd, "--check-only"], env=env))
    assert check["check_only"] and not check["signature_verified"] and "product" not in check
    result = json.loads(subprocess.check_output(cmd, env=env))
    assert result["signature_verified"] and result["signing"] == "upload-key", result
    bundle = Path(result["product"])
    original = bundle.read_bytes()
    bad = subprocess.run(cmd, env={**env, release.STORE_PASSWORD: secrets.token_hex(15)},
                         capture_output=True, text=True)
    assert bad.returncode != 0 and "store password" in bad.stderr and bundle.read_bytes() == original
    tool = ["java", "-jar", args.bundletool]
    xml = subprocess.check_output([*tool, "dump", "manifest", f"--bundle={bundle}"])
    manifest = ET.fromstring(xml)
    ns = "{http://schemas.android.com/apk/res/android}"
    assert manifest.get("package") == APP_ID and manifest.get(ns + "versionCode") == "42", xml
    assert manifest.get(ns + "versionName") == "1.2.3", xml
    assert bool(manifest.find("application").get(ns + "icon")) != args.no_icon, xml
    apks = tmp / "test.apks"
    # bundletool accepts only file: or pass:; this private temp dir holds the throwaway key.
    test_password = tmp / "test-only.txt"
    test_password.write_text(env[release.STORE_PASSWORD] + "\n")
    subprocess.run([*tool, "build-apks", f"--bundle={bundle}", f"--output={apks}", "--mode=universal",
                    f"--ks={keystore}", f"--ks-key-alias={alias}", f"--ks-pass=file:{test_password}"],
                   check=True)
    with zipfile.ZipFile(apks) as z:
        apk = z.extract("universal.apk", tmp)
    with zipfile.ZipFile(apk) as z:
        assert z.read("assets/genesis/boot.gpkg") == args.payload.read_bytes()
        assert "lib/arm64-v8a/libmain.so" in z.namelist()
    print("AAB verified, including universal APK reconstruction (temporary test key only):", bundle)


def check_ios(args, tmp, icon):
    from PIL import Image
    config = {"app_id": APP_ID, "version": "1.2.3", "build_number": 42}
    app = tmp / "Payload" / "GenesisMobile.app"
    shutil.copytree(args.ios_app, app)
    with Image.open(icon) as image:
        release.ios_catalog(tmp, app, image, config)
    info = plistlib.loads((app / "Info.plist").read_bytes())
    assert info["CFBundleVersion"] == "42" and info["CFBundleShortVersionString"] == "1.2.3"
    assert "CFBundleIcons" in info and "CFBundleIcons~ipad" in info, info
    # Local ad-hoc code signature solely for testing the archive round trip.
    # This is deliberately not an option on the production export path.
    release.run("codesign", "--force", "--sign", "-", app)
    archive = release.ios_archive(app, tmp, args.payload)
    with zipfile.ZipFile(archive) as z:
        assert "Payload/GenesisMobile.app/Assets.car" in z.namelist()
    print("iOS device app + actool + local ad-hoc signature + IPA round trip verified; NOT distribution signed")


if __name__ == "__main__":
    from PIL import Image
    parser = argparse.ArgumentParser()
    parser.add_argument("game", type=Path, help="Known-good .gpkg before mobile conversion")
    parser.add_argument("--ios-app", type=Path, help="Unsigned org.genesis.releasecheck device .app")
    parser.add_argument("--bundletool", type=Path, help="bundletool-all.jar")
    parser.add_argument("--no-icon", action="store_true", help="Check Android export without a custom launcher icon")
    parser.add_argument("--output", type=Path, default=ROOT / "build/p34/test-only")
    options = parser.parse_args()
    if not options.ios_app and not options.bundletool:
        parser.error("Select --ios-app or --bundletool")
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        options.payload = prepare_package(options.game, root / "expected.gpkg")[0]
        artwork = root / "Icon.png"
        Image.new("RGB", (1024, 1024), "#238bc1").save(artwork)
        if options.ios_app:
            check_ios(options, root, artwork)
        if options.bundletool:
            check_android(options, root, artwork)
