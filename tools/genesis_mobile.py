"""Native Genesis Player packaging for arm64 Android, iOS and iOS Simulator."""
import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path

from mobile_assets import prepare_package
import mobile_release
from mobile_modules import ModulePlan, product_sizes

ROOT = Path(__file__).resolve().parents[1]


def run(*cmd):
    subprocess.run([str(x) for x in cmd], check=True, stdout=sys.stderr)


def latest(parent, pattern):
    versions = [d for d in parent.glob(pattern) if re.fullmatch(r"\d+(\.\d+)*", d.name)]
    if not versions:
        raise ValueError(f"Missing {parent}/{pattern}")
    return max(versions, key=lambda p: tuple(map(int, p.name.split("."))))


def load_icon(path):
    if not path:
        return None
    try:
        from PIL import Image
    except ImportError as exc:
        raise ValueError("Install Pillow to use --icon") from exc
    with Image.open(path, formats=["PNG"]) as image:
        if image.width != image.height or not 1 <= image.width <= 4096:
            raise ValueError("--icon expects a square PNG, up to 4096x4096")
        return image.convert("RGBA")


def android_resources(tmp, tools, title, icon, release=None):
    ns = "http://schemas.android.com/apk/res/android"
    ET.register_namespace("android", ns)
    manifest = ET.parse(ROOT / "mobile/AndroidManifest.xml")
    if release:
        manifest.getroot().set(f"{{{ns}}}versionCode", str(release["build_number"]))
        manifest.getroot().set(f"{{{ns}}}versionName", release["version"])
    application = manifest.find("application")
    application.set(f"{{{ns}}}label", title)
    resources = []
    if icon is not None:
        application.set(f"{{{ns}}}icon", "@mipmap/game_icon")
        mipmap = tmp / "res/mipmap-xxxhdpi"
        mipmap.mkdir(parents=True)
        icon.resize((192, 192)).save(mipmap / "game_icon.png")
        resources = [tmp / "icons.zip"]
        run(tools / "aapt2", "compile", "--dir", tmp / "res", "-o", *resources)
    manifest.write(tmp / "AndroidManifest.xml", encoding="utf-8", xml_declaration=True)
    return resources


def ios_resources(bundle, title, icon):
    path = bundle / "Info.plist"
    info = plistlib.loads(path.read_bytes())
    info.update(CFBundleName=title, CFBundleDisplayName=title)
    if icon is not None:
        # Device/simulator builds use loose PNG icons, not an App Store catalog.
        for filename, size in (("Game60@2x", 120), ("Game60@3x", 180),
                               ("Game76@2x", 152), ("Game83.5@2x", 167)):
            icon.convert("RGB").resize((size, size)).save(bundle / (filename + ".png"))
        for key, names in (("CFBundleIcons", ["Game60"]), ("CFBundleIcons~ipad", ["Game76", "Game83.5"])):
            info[key] = {"CFBundlePrimaryIcon": {"CFBundleIconFiles": names}}
    path.write_bytes(plistlib.dumps(info))


AAR_SOURCE = ROOT / "mobile/aar"


def android_library(tmp, sdl, payload, out, bundled):
    """Only include the selected SDK inputs, even when reusing an APK build cache."""
    jar = tmp / "classes.jar"
    with zipfile.ZipFile(jar, "w", compression=zipfile.ZIP_DEFLATED) as classes:
        for path in sorted((tmp / "classes").rglob("*.class")):
            classes.write(path, path.relative_to(tmp / "classes").as_posix())
        for name in ("org/genesis/player/GenesisActivity.class", "org/libsdl/app/SDLActivity.class"):
            if name not in classes.namelist():
                raise ValueError(f"Missing Android class: {name}")
    product = tmp / "GenesisPlayer.aar"
    with zipfile.ZipFile(product, "w", compression=zipfile.ZIP_DEFLATED) as aar:
        aar.write(AAR_SOURCE / "AndroidManifest.xml", "AndroidManifest.xml")
        aar.write(AAR_SOURCE / "proguard.txt", "proguard.txt")
        aar.write(jar, "classes.jar")
        aar.write(tmp / "libgenesis_player.so", "jni/arm64-v8a/libgenesis_player.so")
        aar.write(tmp / "libSDL2.so", "jni/arm64-v8a/libSDL2.so")
        aar.write(payload / "DejaVuSans.ttf", "assets/genesis/DejaVuSans.ttf")
        aar.write(AAR_SOURCE / "DejaVuSans-LICENSE.txt", "assets/genesis/licenses/DejaVuSans.txt")
        aar.write(sdl / "LICENSE.txt", "assets/genesis/licenses/SDL2.txt")
        if bundled:
            aar.write(payload / "boot.gpkg", "assets/genesis/boot.gpkg", zipfile.ZIP_STORED)
    return Path(shutil.copy2(product, out / product.name))


def android_package(sdk, ndk, sdl, build, out, app_id, title, icon, release=None, *, aar=False, bundled=True):
    tools = latest(sdk / "build-tools", "*")
    jar = sdk / "platforms/android-35/android.jar"
    strip = next((ndk / "toolchains/llvm/prebuilt").glob("*/bin/llvm-strip"), None)
    if not strip or not jar.is_file() or (not aar and not (tools / "d8").is_file()):
        raise ValueError("Install Android SDK platform 35, build tools 35 and NDK r27 or later")
    java = sdl / "android-project/app/src/main/java/org/libsdl/app"
    with tempfile.TemporaryDirectory(dir=build) as work:
        tmp = Path(work)
        classes = tmp / "classes"
        classes.mkdir()
        run("javac", "-encoding", "UTF-8", "-source", "8", "-target", "8",
            "-bootclasspath", os.pathsep.join(map(str, [jar, tools / "core-lambda-stubs.jar"])),
            "-d", classes, *sorted(java.glob("*.java")), *([AAR_SOURCE / "GenesisActivity.java"] if aar else []))
        for lib in ("libgenesis_player.so" if aar else "libmain.so", "libSDL2.so"):
            run(strip, "--strip-unneeded", "-o", tmp / lib, build / "lib" / lib)
        if aar:
            return android_library(tmp, sdl, build / "mobile/payload", out, bundled)
        run(tools / "d8", "--min-api", 28, "--lib", jar, "--output", tmp, *sorted(classes.rglob("*.class")))
        unsigned = tmp / "unsigned.apk"
        resources = android_resources(tmp, tools, title, icon, release)
        run(tools / "aapt2", "link", "-I", jar, "--manifest", tmp / "AndroidManifest.xml",
            "--rename-manifest-package", app_id, "-o", unsigned, *(["--proto-format"] if release else []), *resources)
        if release:
            return mobile_release.android_bundle(unsigned, tmp, build / "mobile/payload", out, release)
        with zipfile.ZipFile(unsigned, "a", compression=zipfile.ZIP_DEFLATED) as apk:
            apk.write(tmp / "classes.dex", "classes.dex")
            for asset in ("boot.gpkg", "DejaVuSans.ttf"):
                apk.write(build / "mobile/payload" / asset, "assets/genesis/" + asset, zipfile.ZIP_STORED)
            for lib in ("libmain.so", "libSDL2.so"):
                apk.write(tmp / lib, "lib/arm64-v8a/" + lib)
        aligned = tmp / "aligned.apk"
        run(tools / "zipalign", "-f", "4", unsigned, aligned)
        # A local debug signing identity, reused only within this build directory.
        key = build / "genesis-debug.p12"
        if not key.exists():
            run("keytool", "-genkeypair", "-keystore", key, "-storetype", "PKCS12",
                "-alias", "genesisdebug", "-storepass", "android", "-keyalg", "RSA",
                "-keysize", "2048", "-validity", "3650", "-dname", "CN=Genesis Debug")
        apk = tmp / "GenesisMobile-debug.apk"
        run(tools / "apksigner", "sign", "--ks", key, "--ks-pass", "pass:android", "--out", apk, aligned)
        run(tools / "apksigner", "verify", apk)
        with zipfile.ZipFile(apk) as z:
            if z.read("assets/genesis/boot.gpkg") != (build / "mobile/payload/boot.gpkg").read_bytes():
                raise ValueError("APK package mismatch")
        return Path(shutil.copy2(apk, out / apk.name))


def installation_target(platform, serial, sdk):
    if platform == "android":
        adb = sdk / "platform-tools/adb"
        lines = subprocess.check_output([adb, "devices"], text=True).splitlines()
        devices = [line.split()[0] for line in lines if line.split()[1:] == ["device"]]
    else:
        result = subprocess.check_output(["xcrun", "simctl", "list", "devices", "booted", "--json"])
        devices = [device["udid"] for runtime, group in json.loads(result)["devices"].items()
                   if ".iOS-" in runtime for device in group if device.get("state") == "Booted"]
    if (serial and serial not in devices) or (not serial and len(devices) != 1):
        raise ValueError(f"Select one online {platform} device with --device. Available: {devices}")
    return serial or devices[0]


def install(platform, sdk, device, product, app_id):
    if platform == "android":
        adb = [sdk / "platform-tools/adb", "-s", device]
        run(*adb, "install", "-r", product)
        run(*adb, "shell", "am", "start", "-W", "-n", app_id + "/org.libsdl.app.SDLActivity")
    elif platform == "ios-simulator":
        run("xcrun", "simctl", "install", device, product)
        run("xcrun", "simctl", "launch", "--terminate-running-process", device, app_id)


def export(args):
    aar = args.format == "aar"
    if aar:
        if args.platform != "android":
            raise ValueError("--format aar requires --platform android")
        if args.install or args.device or any(v is not None for v in (args.app_id, args.app_name, args.icon)):
            raise ValueError("AAR host controls --app-id, --app-name, --icon, --install and --device")
        if not args.target and args.modules != "full":
            raise ValueError("An AAR with host-provided assets requires --modules full")
    elif not args.target:
        raise ValueError("Specify a Genesis project directory or .gpkg")
    if args.splat_lod is not None and not args.target:
        raise ValueError("--splat-lod requires a bundled project or .gpkg")
    if args.device and not args.install:
        raise ValueError("--device requires --install")
    if args.install and (args.check_only or args.platform == "ios"):
        raise ValueError("--install requires an Android or iOS simulator build; iOS devices need provisioning")
    if not args.check_only and not args.output:
        raise ValueError("Specify an output directory with -o")
    source = Path(args.target).expanduser().resolve() if args.target else None
    if source and source.name == "genesis.project.json":
        source = source.parent
    release = mobile_release.release_options(args, source)
    out = Path(args.output).expanduser().resolve() if args.output else None
    build = (Path(args.build_dir).expanduser() if args.build_dir else ROOT / "build-mobile" / args.platform).resolve()
    if source and source.is_dir() and any(d and (d == source or source in d.parents) for d in (build, out)):
        raise ValueError("Keep mobile builds and products outside the packaged project")
    if source and source.is_file() and not args.check_only and source in (
            (build / "game.gpkg").resolve(), (build / "mobile/payload/boot.gpkg").resolve(),
            (out / "GenesisMobile.app/boot.gpkg").resolve(), (out / "GenesisPlayer.aar").resolve()):
        raise ValueError("Choose separate build and output paths to preserve the input package")
    icon = load_icon(args.icon)
    if args.format == "ipa" and (icon is None or icon.size != (1024, 1024)):
        raise ValueError("Signed IPA requires --icon with a 1024x1024 PNG")
    with tempfile.TemporaryDirectory(prefix="genesis-mobile-") as work:
        package = source
        if source and source.is_dir():
            package = Path(work) / "game.gpkg"
            run(sys.executable, ROOT / "tools/genesis_cli.py", "pack", source, "-o", package)
        elif source and args.modules == "auto" and not args.check_only:
            # Scan a private snapshot. A simultaneous Editor save must not mix the
            # previous package's decoder selection with a newly written payload.
            package = Path(work) / "input" / source.name
            package.parent.mkdir()
            shutil.copyfile(source, package)
        plan = ModulePlan(args.modules)
        gpkg, changes = None, []
        if package:
            gpkg, title, app_id, changes = prepare_package(package, Path(work) / "converted.gpkg", plan,
                                                         splat_lod=args.splat_lod)
        result = {"ok": True, "platform": args.platform,
                  "quality": args.quality, "tier": args.tier, "profile": args.profile, "migrations": changes,
                  "modules": plan.report(),
                  "source_package_bytes": package.stat().st_size if package else 0,
                  "mobile_package_bytes": gpkg.stat().st_size if gpkg else 0}
        if aar:
            result.update(format="aar", game_asset="bundled" if gpkg else "host", abi="arm64-v8a", min_sdk=28)
        else:
            app_id = args.app_id if args.app_id is not None else app_id
            title = (args.app_name if args.app_name is not None else title).strip()
            if not re.fullmatch(r"[a-zA-Z][a-zA-Z0-9]*(\.[a-zA-Z][a-zA-Z0-9]*)+", app_id) or len(app_id) > 155:
                raise ValueError("Invalid application ID")
            if not title or title.startswith(("@", "?")) or not title.isprintable():
                raise ValueError("Invalid application name")
            result.update(app_id=app_id, app_name=title)
        if release:
            result.update(format=args.format, version=args.version, build_number=args.build_number,
                          distribution=release.get("method", "android-upload"), signature_verified=False)
        for change in changes:
            print(f"Mobile export copy: {change}", file=sys.stderr)
        if args.check_only:
            return dict(result, check_only=True)
        out.mkdir(parents=True, exist_ok=True)
        build.mkdir(parents=True, exist_ok=True)
        # CMake, the staged payload and debug key are shared by exports using this cache.
        with (build / ".export.lock").open("a") as lock:
            if os.name == "posix":
                import fcntl
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError as exc:
                    raise ValueError(f"Another export is using {build}") from exc
            return build_mobile(args, gpkg, build, out, result, icon, release)


def build_mobile(args, gpkg, build, out, result, icon, release=None):
    aar = args.format == "aar"
    platform, app_id, title = args.platform, result.get("app_id", "org.genesis.player"), result.get("app_name")
    # GUI launches on macOS often do not inherit a developer's shell environment.
    config = ROOT / "build-mobile/toolchain.local.json"
    local = json.loads(config.read_text(encoding="utf-8")) if config.is_file() else {}
    if not isinstance(local, dict) or not all(isinstance(v, str) for v in local.values()):
        raise ValueError(f"{config}: expected toolchain paths as JSON strings")
    sdl = Path(args.sdl_source or os.environ.get("GENESIS_SDL_SOURCE") or
               local.get("sdl_source") or "~/emsdk/upstream/emscripten/cache/ports/sdl2/SDL-release-2.32.10").expanduser().resolve()
    if not (sdl / "include/SDL.h").is_file():
        raise ValueError("Set --sdl-source to the SDL2 2.32.10 source tree")
    sdk = Path(os.getenv("ANDROID_SDK_ROOT") or os.getenv("ANDROID_HOME") or
               local.get("android_sdk") or "~/Library/Android/sdk").expanduser().resolve()
    device = installation_target(platform, args.device, sdk) if args.install else None
    staged = build / "game.gpkg" if gpkg else None
    if gpkg and staged.resolve() != gpkg:
        shutil.copyfile(gpkg, staged)
    removed = result["modules"]["removed"]
    digest = ""
    if removed:
        with gpkg.open("rb") as stream:
            checksum = hashlib.sha256()
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                checksum.update(block)
            digest = checksum.hexdigest()
    # Always reset both cache entries, even on a full export after an auto build.
    options = ["-DCMAKE_BUILD_TYPE=Release", f"-DGENESIS_MOBILE_TRIM={';'.join(removed)}",
               f"-DGENESIS_MOBILE_TRIM_SHA256={digest}", f"-DGENESIS_SDL_SOURCE={sdl}",
               f"-DGENESIS_MOBILE_QUALITY={args.quality}", f"-DGENESIS_MOBILE_TIER={args.tier}",
               f"-DGENESIS_MOBILE_PROFILE={'ON' if args.profile else 'OFF'}",
               f"-DGENESIS_MOBILE_PACKAGE={staged or ''}", f"-DGENESIS_MOBILE_ID={app_id}",
               f"-DGENESIS_ANDROID_AAR={'ON' if aar else 'OFF'}"]
    if platform == "android":
        studio_jdk = Path("/Applications/Android Studio.app/Contents/jbr/Contents/Home")
        if not os.getenv("JAVA_HOME") and (studio_jdk / "bin/javac").is_file():
            os.environ["JAVA_HOME"] = str(studio_jdk)
        if os.getenv("JAVA_HOME"):
            os.environ["PATH"] = str(Path(os.environ["JAVA_HOME"]) / "bin") + os.pathsep + os.getenv("PATH", "")
        ndk_home = os.getenv("ANDROID_NDK_HOME") or local.get("android_ndk")
        ndk = Path(ndk_home).expanduser().resolve() if ndk_home else latest(sdk / "ndk", "*")
        version = re.search(r"Pkg.Revision\s*=\s*(\d+)", (ndk / "source.properties").read_text())
        if not version or int(version[1]) < 27:
            raise ValueError("Set ANDROID_NDK_HOME to an NDK r27 or later")
        options += [f"-DCMAKE_TOOLCHAIN_FILE={ndk}/build/cmake/android.toolchain.cmake",
                    "-DANDROID_ABI=arm64-v8a", "-DANDROID_PLATFORM=android-28",
                    "-DANDROID_STL=c++_static", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON"]
    else:
        sdk_name = "iphoneos" if platform == "ios" else "iphonesimulator"
        options += ["-DCMAKE_SYSTEM_NAME=iOS", "-DCMAKE_OSX_DEPLOYMENT_TARGET=16.0",
                    "-DCMAKE_OSX_ARCHITECTURES=arm64", f"-DCMAKE_OSX_SYSROOT={sdk_name}"]
    run("cmake", "-S", ROOT, "-B", build, "-G", "Ninja", *options)
    run("cmake", "--build", build, "--target", "GenesisMobile", "-j", os.getenv("CMAKE_BUILD_PARALLEL_LEVEL") or "8")
    if platform == "android":
        if gpkg and (build / "mobile/payload/boot.gpkg").read_bytes() != gpkg.read_bytes():
            raise ValueError("Android package mismatch")
        product = android_package(sdk, ndk, sdl, build, out, app_id, title, icon, release,
                                  aar=aar, bundled=gpkg is not None)
        signing = "host" if aar else ("upload-key" if release else "debug")
    else:
        product = out / "GenesisMobile.app"
        bundle = build / "bin/GenesisMobile.app"
        if (bundle / "boot.gpkg").read_bytes() != gpkg.read_bytes():
            raise ValueError("App package mismatch")
        if product.resolve() == bundle.resolve():
            raise ValueError("Choose an iOS product directory outside the CMake bin directory")
        if release:
            product = mobile_release.ios_release(bundle, gpkg, out, title, icon, release)
            signing = "distribution"
        else:
            run("ditto", bundle, product)
            ios_resources(product, title, icon)
            if platform == "ios-simulator":
                run("codesign", "--force", "-s", "-", product)
                run("codesign", "--verify", product)
            signing = "simulator" if platform == "ios-simulator" else "requires_provisioning"
    if release:
        result["signature_verified"] = True
    result["size_bytes"] = product_sizes(product)
    if device:
        install(platform, sdk, device, product, app_id)
    return dict(result, product=str(product), signing=signing, installed_device=device)
