#!/usr/bin/env bash
# ============================================================================
# Genesis Render - fetch the prebuilt wgpu-native library for the WebGPU RHI.
#
# Installs into ../deps/wgpu-native with the layout CMake expects:
#   include/webgpu/webgpu.h (+ wgpu.h extras)
#   lib/libwgpu_native.{so,dylib,a}  (or wgpu_native.lib on Windows)
#
# Usage:
#   scripts/fetch_webgpu.sh [version]      # default: pinned release tag
#   WGPU_VERSION=vX.Y.Z scripts/fetch_webgpu.sh
#
# After this, configure with:
#   ./build.sh --webgpu                 (auto-detects ../deps/wgpu-native)
#   cmake -DGENESIS_BACKEND_WEBGPU=ON -DGENESIS_WGPU_ROOT=$PWD/../deps/wgpu-native ..
#
# The WebGPU backend uses wgpu-native's SPIR-V passthrough
# (WGPUShaderSourceSPIRV, instance feature ShaderSourceSPIRV), so the exact
# same baked SPIR-V shaders as the Vulkan backend are consumed - no WGSL
# translation step is required.  On macOS wgpu-native runs on Metal; on Linux
# it runs on Vulkan (lavapipe works headless).
# ============================================================================
set -euo pipefail

VERSION="${1:-${WGPU_VERSION:-v29.0.1.1}}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$ROOT/../deps"
OUT="$DEPS/wgpu-native"

UNAME_S="$(uname -s)"
UNAME_M="$(uname -m)"
case "$UNAME_S" in
    Linux*)  OS=linux ;;
    Darwin*) OS=macos ;;
    MINGW*|MSYS*|CYGWIN*) OS=windows ;;
    *) echo "unsupported OS: $UNAME_S" >&2; exit 1 ;;
esac
case "$UNAME_M" in
    x86_64|amd64) ARCH=x86_64 ;;
    arm64|aarch64) ARCH=aarch64 ;;
    *) echo "unsupported architecture: $UNAME_M" >&2; exit 1 ;;
esac

ASSET="wgpu-${OS}-${ARCH}-release.zip"
URL="https://github.com/gfx-rs/wgpu-native/releases/download/${VERSION}/${ASSET}"

mkdir -p "$DEPS"
TMP_ZIP="$DEPS/${ASSET}"
echo "==> downloading $URL"
if command -v curl >/dev/null 2>&1; then
    curl -fL --retry 3 -o "$TMP_ZIP" "$URL"
elif command -v wget >/dev/null 2>&1; then
    wget -O "$TMP_ZIP" "$URL"
else
    echo "curl or wget required" >&2; exit 1
fi

rm -rf "$OUT"
mkdir -p "$OUT"
if command -v unzip >/dev/null 2>&1; then
    unzip -q -o "$TMP_ZIP" -d "$OUT"
else
    python3 - "$TMP_ZIP" "$OUT" <<'PY'
import sys, zipfile, os
with zipfile.ZipFile(sys.argv[1]) as z:
    z.extractall(sys.argv[2])
PY
fi
rm -f "$TMP_ZIP"

# Normalise the archive layout to exactly:
#   $OUT/include/webgpu/webgpu.h
#   $OUT/lib/libwgpu_native.{so,dylib,a}
# Release zips occasionally nest under <triplet>/ or release/ and the layout is
# identical on Linux/macOS/Windows, so locate the pieces portably (BSD find on
# macOS does not support GNU -printf) and copy them up.
mkdir -p "$OUT/include" "$OUT/lib"

if [[ ! -f "$OUT/include/webgpu/webgpu.h" ]]; then
    HDR="$(find "$OUT" -type f -path '*/include/webgpu/webgpu.h' 2>/dev/null | head -1 || true)"
    if [[ -n "$HDR" ]]; then
        INC_ROOT="$(cd "$(dirname "$HDR")/../.." && pwd)"
        # Copy headers (merge; do not delete the already-populated $OUT).
        cp -a "$INC_ROOT/include/." "$OUT/include/" 2>/dev/null || true
        # Some packages keep headers at <root>/include; copy any sibling libs too.
        if [[ -d "$INC_ROOT/lib" ]]; then cp -a "$INC_ROOT/lib/." "$OUT/lib/" 2>/dev/null || true; fi
        if [[ -d "$INC_ROOT/release/lib" ]]; then cp -a "$INC_ROOT/release/lib/." "$OUT/lib/" 2>/dev/null || true; fi
        if [[ -d "$INC_ROOT/release" ]]; then
            find "$INC_ROOT/release" -maxdepth 2 -name 'libwgpu_native*' -exec cp -a {} "$OUT/lib/" \; 2>/dev/null || true
        fi
    fi
fi

# Gather every native library from anywhere in the extracted tree into lib/.
# Enumerate first (excluding the destination dir) so copying does not mutate
# the tree find is walking.
MAPFILE="$(find "$OUT" -type f \( -name 'libwgpu_native*.so*' -o -name 'libwgpu_native*.dylib' \
    -o -name 'libwgpu_native*.a' -o -name 'wgpu_native.lib' -o -name 'wgpu_native.dll' \) \
    -not -path "$OUT/lib/*" 2>/dev/null || true)"
if [[ -n "$MAPFILE" ]]; then
    while IFS= read -r lib; do
        [[ -n "$lib" && -f "$lib" ]] && cp -a "$lib" "$OUT/lib/" || true
    done <<< "$MAPFILE"
fi

if [[ ! -f "$OUT/include/webgpu/webgpu.h" ]]; then
    echo "ERROR: extraction did not produce include/webgpu/webgpu.h under $OUT" >&2
    find "$OUT" -maxdepth 4 | head -40 >&2
    exit 1
fi
if ! find "$OUT/lib" -type f \( -name 'libwgpu_native*' -o -name 'wgpu_native.*' \) | grep -q .; then
    echo "ERROR: no wgpu-native library found under $OUT/lib" >&2
    find "$OUT" -maxdepth 4 -type f -name '*wgpu*' | head -20 >&2
    exit 1
fi

echo "==> wgpu-native ${VERSION} (${OS}/${ARCH}) installed at $OUT"
echo "    configure: cmake -DGENESIS_BACKEND_WEBGPU=ON -DGENESIS_WGPU_ROOT=\"$OUT\" -B build"
