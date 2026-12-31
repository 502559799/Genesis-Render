"""Opt-in, offline signing for the native Player. Never install or upload products."""
import datetime
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path


STORE_PASSWORD = "GENESIS_ANDROID_STORE_PASSWORD"
KEY_PASSWORD = "GENESIS_ANDROID_KEY_PASSWORD"


def run(*cmd, env=None):
    subprocess.run([str(c) for c in cmd], check=True, stdout=sys.stderr, stdin=subprocess.DEVNULL, env=env)


def release_options(args, source):
    """Require explicit user inputs; do not infer a release identity from a machine."""
    kind = args.format
    # Scope credentials to JDK signing tools, not project packing, CMake or bundletool.
    passwords = {k: os.environ.pop(k) for k in (STORE_PASSWORD, KEY_PASSWORD) if k in os.environ}
    if not kind or kind == "aar":
        if args.signing_config is not None or args.version is not None or args.build_number is not None:
            raise ValueError("Signing and version options require --format aab or ipa")
        return None
    if args.platform != {"aab": "android", "ipa": "ios"}[kind] or args.install or args.profile:
        raise ValueError("Use aab with android or ipa with ios; --install and --profile are not release options")
    if not args.app_id or not args.signing_config:
        raise ValueError("Signed exports require explicit --app-id and --signing-config")
    if not re.fullmatch(r"[A-Za-z][A-Za-z0-9]*(\.[A-Za-z][A-Za-z0-9]*)+", args.app_id) or len(args.app_id) > 155:
        raise ValueError("Invalid application ID")
    if not re.fullmatch(r"[0-9]{1,4}(\.[0-9]{1,3}){0,2}", args.version or ""):
        raise ValueError("Set --version to a numeric release version, e.g. 1.2.0")
    limit = 2100000000 if kind == "aab" else 9999
    if not args.build_number or not 1 <= args.build_number <= limit:
        raise ValueError(f"Set --build-number between 1 and {limit}")
    config = Path(args.signing_config).expanduser().resolve()
    roots = []
    if source.is_dir():
        project = json.loads((source / "genesis.project.json").read_text(encoding="utf-8"))
        if not isinstance(project, dict) or not isinstance(project.get("asset_root", "."), str):
            raise ValueError("Invalid project asset root")
        roots = [source, (source / project.get("asset_root", ".")).resolve()]

    def external(path):
        path = Path(path).expanduser()
        if not path.is_absolute():
            raise ValueError("Use absolute paths for signing files")
        path = path.resolve()
        if not path.is_file() or any(root in path.parents for root in roots):
            raise ValueError(f"Expected an existing file outside the game project: {path}")
        return path

    data = json.loads(external(config).read_text(encoding="utf-8"))
    required = {"keystore", "alias"} if kind == "aab" else {"identity", "provisioning_profile"}
    allowed = required | ({"bundletool"} if kind == "aab" else set())
    if (not isinstance(data, dict) or not required <= data.keys() <= allowed or
            not all(isinstance(v, str) and v.strip() for v in data.values())):
        raise ValueError(f"Invalid {kind} config. Required: {sorted(required)}. Do not put passwords in JSON.")
    data.update(version=args.version, build_number=args.build_number, app_id=args.app_id)
    if kind == "aab":
        data["keystore"] = external(data["keystore"])
        if (data["keystore"].name in ("genesis-debug.p12", "debug.keystore") or
                data["alias"].lower() in ("genesisdebug", "androiddebugkey") or data["alias"].startswith("-")):
            raise ValueError("Use an upload key, not the Android debug key")
        if "bundletool" in data:
            data["tool"] = ["java", "-jar", str(external(data["bundletool"]))]
        elif shutil.which("bundletool"):
            data["tool"] = ["bundletool"]
        else:
            raise ValueError("Install bundletool or specify its all-in-one JAR in signing config")
        if not passwords.get(STORE_PASSWORD):
            raise ValueError(f"Set {STORE_PASSWORD} in the launching environment, not on the command line")
        data["passwords"] = passwords
        jdk = Path(os.getenv("JAVA_HOME") or "/Applications/Android Studio.app/Contents/jbr/Contents/Home")
        keytool = jdk / "bin/keytool"
        check = subprocess.run([keytool if keytool.is_file() else "keytool", "-list", "-keystore", data["keystore"],
                                "-alias", data["alias"], "-storepass:env", STORE_PASSWORD],
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, env={**os.environ, **passwords})
        if check.returncode:
            raise ValueError("Cannot open the upload keystore. Check the alias and store password.")
    else:
        if not re.fullmatch(r"[0-9a-fA-F]{40}", data["identity"]):
            raise ValueError("Select the exact 40-hex codesign identity from security find-identity")
        path = external(data["provisioning_profile"])
        data["profile_bytes"] = path.read_bytes()
        raw = subprocess.check_output(["security", "cms", "-D"], input=data["profile_bytes"])
        profile = plistlib.loads(raw)
        data["entitlements"], data["method"] = check_profile(profile, args.app_id, data["identity"])
        identities = subprocess.check_output(["security", "find-identity", "-v", "-p", "codesigning"], text=True)
        if not any(data["identity"].upper() in line.upper().split() and
                   ('"Apple Distribution:' in line or '"iPhone Distribution:' in line)
                   for line in identities.splitlines()):
            raise ValueError("The requested distribution identity is not available in the current keychain")
    return data


def check_profile(profile, app_id, identity):
    expires = profile.get("ExpirationDate")
    if (not isinstance(expires, datetime.datetime) or
            expires.replace(tzinfo=datetime.timezone.utc) <= datetime.datetime.now(datetime.timezone.utc)):
        raise ValueError("Expired or invalid provisioning profile")
    if "iOS" not in profile.get("Platform", []):
        raise ValueError("Expected an iOS provisioning profile")
    ent = profile.get("Entitlements", {})
    team = ent.get("com.apple.developer.team-identifier")
    if not team or team not in profile.get("TeamIdentifier", []):
        raise ValueError("Provisioning team mismatch")
    identifier = ent.get("application-identifier", "")
    prefix, _, pattern = identifier.partition(".")
    if prefix not in profile.get("ApplicationIdentifierPrefix", []) or not (
            pattern == app_id or (pattern.endswith("*") and app_id.startswith(pattern[:-1]))):
        raise ValueError("Provisioning profile does not match --app-id")
    # Keychain signing identities are named by their certificate fingerprint.
    if not any(hashlib.sha1(cert).hexdigest() == identity.lower() for cert in profile.get("DeveloperCertificates", [])):
        raise ValueError("Signing certificate is not included in the provisioning profile")
    if ent.get("get-task-allow"):
        raise ValueError("Use a distribution profile, not a development profile")
    method = "ad-hoc" if profile.get("ProvisionedDevices") else (
        "enterprise" if profile.get("ProvisionsAllDevices") else "app-store")
    # The Player has no push, iCloud, shared-keychain or other optional capabilities.
    result = {"application-identifier": f"{prefix}.{app_id}", "com.apple.developer.team-identifier": team,
              "get-task-allow": False}
    if ent.get("beta-reports-active"):
        result["beta-reports-active"] = True
    return result, method


def android_bundle(proto, tmp, payload, out, config):
    """Convert aapt2's protobuf APK into a base module; sign the final AAB, not an APK."""
    module = tmp / "base.zip"
    with zipfile.ZipFile(proto) as resources, zipfile.ZipFile(module, "w", zipfile.ZIP_DEFLATED) as base:
        for name in resources.namelist():
            if name == "AndroidManifest.xml":
                base.writestr("manifest/AndroidManifest.xml", resources.read(name))
            elif name == "resources.pb" or name.startswith("res/"):
                base.writestr(name, resources.read(name))
        base.write(tmp / "classes.dex", "dex/classes.dex")
        for asset in ("boot.gpkg", "DejaVuSans.ttf"):
            base.write(payload / asset, "assets/genesis/" + asset)
        for lib in ("libmain.so", "libSDL2.so"):
            base.write(tmp / lib, "lib/arm64-v8a/" + lib)
    bundle = tmp / "game.aab"
    run(*config["tool"], "build-bundle", f"--modules={module}", f"--output={bundle}")
    key = ["-keystore", config["keystore"], "-storepass:env", STORE_PASSWORD]
    password = ["-keypass:env", KEY_PASSWORD] if KEY_PASSWORD in config["passwords"] else []
    env = {**os.environ, **config["passwords"]}
    run("jarsigner", *key, *password, bundle, config["alias"], env=env)
    run("jarsigner", "-verify", "-strict", *key, bundle, config["alias"], env=env)
    run(*config["tool"], "validate", f"--bundle={bundle}")
    with zipfile.ZipFile(bundle) as archive:
        for name in ("BundleConfig.pb", "base/manifest/AndroidManifest.xml", "base/dex/classes.dex",
                     "base/lib/arm64-v8a/libmain.so", "base/lib/arm64-v8a/libSDL2.so", "base/assets/genesis/DejaVuSans.ttf"):
            if name not in archive.namelist() or not archive.getinfo(name).file_size:
                raise ValueError(f"Missing or empty AAB entry: {name}")
        if ("base/assets/genesis/boot.gpkg" not in archive.namelist() or
                archive.read("base/assets/genesis/boot.gpkg") != (payload / "boot.gpkg").read_bytes()):
            raise ValueError("AAB package mismatch")
    return publish(bundle, out, config)


def ios_catalog(work, app, icon, config):
    """Compile a single-size iOS 16+ AppIcon catalog and merge its generated metadata."""
    catalog = work / "Assets.xcassets"
    icons = catalog / "AppIcon.appiconset"
    icons.mkdir(parents=True)
    info = {"author": "xcode", "version": 1}
    (catalog / "Contents.json").write_text(json.dumps({"info": info}))
    icon.convert("RGB").save(icons / "Icon.png")
    (icons / "Contents.json").write_text(json.dumps({"info": info, "images": [
        {"filename": "Icon.png", "idiom": "universal", "platform": "ios", "size": "1024x1024"}]}))
    partial = work / "partial.plist"
    run("xcrun", "actool", catalog, "--compile", app, "--platform", "iphoneos", "--minimum-deployment-target",
        "16.0", "--target-device", "iphone", "--target-device", "ipad", "--app-icon", "AppIcon",
        "--output-partial-info-plist", partial)
    path = app / "Info.plist"
    doc = plistlib.loads(path.read_bytes())
    if doc["CFBundleIdentifier"] != config["app_id"] or not (app / "Assets.car").is_file():
        raise ValueError("iOS bundle identifier or compiled icon catalog mismatch")
    doc.update(plistlib.loads(partial.read_bytes()))
    doc.update(CFBundleShortVersionString=config["version"], CFBundleVersion=str(config["build_number"]),
               UIDeviceFamily=[1, 2], CFBundleSupportedPlatforms=["iPhoneOS"])
    path.write_bytes(plistlib.dumps(doc))


def ios_archive(app, work, gpkg):
    archive = work / "game.ipa"
    run("ditto", "-c", "-k", "--norsrc", "--keepParent", app.parent, archive)
    restored = work / "verify"
    run("ditto", "-x", "-k", archive, restored)
    copy = restored / "Payload" / app.name
    run("codesign", "--verify", "--strict", copy)
    if (copy / "boot.gpkg").read_bytes() != gpkg.read_bytes():
        raise ValueError("IPA package mismatch")
    return archive


def ios_release(bundle, gpkg, out, title, icon, config):
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        app = work / "Payload" / bundle.name
        app.parent.mkdir()
        run("ditto", "--norsrc", bundle, app)
        ios_catalog(work, app, icon, config)
        info = app / "Info.plist"
        doc = plistlib.loads(info.read_bytes())
        doc.update(CFBundleName=title, CFBundleDisplayName=title)
        info.write_bytes(plistlib.dumps(doc))
        (app / "embedded.mobileprovision").write_bytes(config["profile_bytes"])
        ent = work / "entitlements.plist"
        ent.write_bytes(plistlib.dumps(config["entitlements"]))
        run("codesign", "--force", "--sign", config["identity"], "--entitlements", ent,
            "--generate-entitlement-der", "--timestamp=none", app)
        run("codesign", "--verify", "--strict", app)
        run("codesign", "--display", f"--extract-certificates={work / 'cert'}", app)
        if hashlib.sha1((work / "cert0").read_bytes()).hexdigest() != config["identity"].lower():
            raise ValueError("IPA signing certificate mismatch")
        archive = ios_archive(app, work, gpkg)
        return publish(archive, out, config)


def publish(archive, out, config):
    product = out / f"{config['app_id']}-{config['version']}-{config['build_number']}{archive.suffix}"
    with tempfile.TemporaryDirectory(dir=out) as work:
        staged = Path(work) / product.name
        shutil.copyfile(archive, staged)
        staged.replace(product)
    return product
