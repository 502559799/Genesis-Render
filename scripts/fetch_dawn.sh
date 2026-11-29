#!/usr/bin/env bash
# ============================================================================
# Genesis Render - prepare a Google Dawn native build for the WebGPU backend.
#
# The Genesis RHI sources support three vendors selected at compile time:
#   GS_WGPU_NATIVE (wgpu-native, default desktop), GS_WGPU_DAWN (this script),
#   and __EMSCRIPTEN__ + emdawnwebgpu (see scripts/build_web.sh).
#
# Dawn does not publish stable per-distro prebuilt tarballs, so this script
# builds from source.  A full Dawn build is long (Tint + deps); expect 20-60 min
# depending on CPU/network.  Dawn's CMake can fetch its own third-party
# dependencies with DAWN_FETCH_DEPENDENCIES=ON (no gclient/depot_tools needed).
#
# Usage:
#   scripts/fetch_dawn.sh [--jobs N] [--source DIR] [--prefix DIR]
#
# Defaults:
#   source : <repo>/../deps/dawn-src
#   prefix : <repo>/../deps/dawn-install
#
# After install, build Genesis with Dawn instead of wgpu-native:
#   cmake -S . -B /tmp/gdawn -DGENESIS_BACKEND_WEBGPU=ON \
#         -DGENESIS_WEBGPU_DAWN=ON -DGENESIS_DAWN_ROOT=<prefix>
#   cmake --build /tmp/gdawn -j
#
# If your network cannot reach the dependency hosts used by Dawn's fetch,
# install depot_tools and follow https://dawn.googlesource.com/dawn
# (`tools/git-sync-deps`) then point GENESIS_DAWN_ROOT at that tree / install.
# ============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEPS_DIR="$(cd "$ROOT/.." && pwd)/deps"
SRC_DIR="${DEPS_DIR}/dawn-src"
PREFIX="${DEPS_DIR}/dawn-install"
JOBS="$(nproc 2>/dev/null || echo 8)"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --source) SRC_DIR="$2"; shift 2 ;;
        --prefix) PREFIX="$2"; shift 2 ;;
        --jobs|-j) JOBS="$2"; shift 2 ;;
        *) echo "unknown arg: $1" >&2; exit 2 ;;
    esac
done

echo "[fetch_dawn] source=$SRC_DIR prefix=$PREFIX jobs=$JOBS"

# ---- 1. Obtain source -------------------------------------------------------
if [[ ! -f "$SRC_DIR/CMakeLists.txt" ]]; then
    mkdir -p "$(dirname "$SRC_DIR")"
    # dawn.googlesource.com is canonical; github.com/google/dawn is a read-only
    # mirror that is reachable from more networks.  Try canonical first.
    if git ls-remote --heads https://dawn.googlesource.com/dawn >/dev/null 2>&1; then
        echo "[fetch_dawn] cloning from dawn.googlesource.com (shallow)..."
        git clone --depth 1 https://dawn.googlesource.com/dawn "$SRC_DIR"
    else
        echo "[fetch_dawn] googlesource unreachable; using github.com/google/dawn mirror..."
        git clone --depth 1 https://github.com/google/dawn "$SRC_DIR"
    fi
else
    echo "[fetch_dawn] source already present: $SRC_DIR (leave untouched)"
fi

# ---- 2. Configure ----------------------------------------------------------
BUILD_DIR="$SRC_DIR/out/release"
cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DDAWN_FETCH_DEPENDENCIES=ON \
    -DDAWN_ENABLE_INSTALL=ON \
    -DDAWN_BUILD_TESTS=OFF \
    -DDAWN_ENABLE_TESTS=OFF \
    -DDAWN_BUILD_BENCHMARKS=OFF \
    -DDAWN_USE_GLFW=OFF \
    -DDAWN_SUPPORTS_GLFW_FOR_WINDOWING=OFF \
    -DDAWN_ENABLE_DESKTOP_GL=OFF \
    -DDAWN_ENABLE_OPENGLES=OFF \
    -DDAWN_ENABLE_VULKAN=ON \
    -DDAWN_ENABLE_D3D12=OFF \
    -DDAWN_ENABLE_METAL=ON

# ---- 3. Build + install ----------------------------------------------------
cmake --build "$BUILD_DIR" -j"$JOBS"
cmake --install "$BUILD_DIR"

echo
echo "[fetch_dawn] installed to $PREFIX"
echo "[fetch_dawn] verify header:"
find "$PREFIX" -name webgpu.h -path '*webgpu*' -print | head -3 || true
echo
echo "Next: configure Genesis with"
echo "  cmake -S '$ROOT' -B /tmp/gdawn -DGENESIS_BACKEND_WEBGPU=ON \\"
echo "        -DGENESIS_WEBGPU_DAWN=ON -DGENESIS_DAWN_ROOT='$PREFIX'"
echo "  cmake --build /tmp/gdawn -j$JOBS"
