#!/usr/bin/env bash
# ============================================================================
# Genesis Render - Emscripten/WebGPU (emdawnwebgpu) browser demo build.
#
# Produces genesis_demo.html/.js/.wasm/.data under:
#   <build-dir>/bin   (default build-web/bin)
#
# Pipeline:
#   1. locate + source the emsdk environment (emcc / emcmake)
#   2. scripts/web_stage_assets.sh -> <build-dir>/web-stage/assets (~9 MB)
#   3. emcmake cmake configure (WebGPU-only, ports for SDL2/zlib, Asyncify)
#   4. cmake --build
#
# Shaders are NOT regenerated during the cross build: the committed
# genesis_shaders_generated.{h,cpp} already contain the WGSL variants
# (re)generated on a host with naga by scripts/build_shaders.py.  Override the
# build dir with BUILD_DIR=/path and parallelism with JOBS=n.
#
# Run:
#   scripts/build_web.sh
#   cd build-web/bin && python3 -m http.server 8080
#   # open http://localhost:8080/genesis_demo.html  (localhost is a secure context)
# ============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build-web}"
STAGE_DIR="${WEB_STAGE_DIR:-${BUILD_DIR}/web-stage}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

# ---- 1. emsdk --------------------------------------------------------------
if ! command -v emcc >/dev/null 2>&1; then
    for candidate in \
        "${EMSDK:-}" \
        "${ROOT}/../deps/emsdk" \
        "${ROOT}/../../deps/emsdk" \
        "${HOME}/Downloads/deps/emsdk" \
        "${ROOT}/../toolchain/emsdk" \
        "${ROOT}/../../toolchain/emsdk" \
        "${HOME}/emsdk" \
        "/opt/emsdk"; do
        if [[ -n "$candidate" && -f "$candidate/emsdk_env.sh" ]]; then
            # shellcheck disable=SC1090
            source "$candidate/emsdk_env.sh" >/dev/null 2>&1 || true
            break
        fi
    done
fi
if ! command -v emcc >/dev/null 2>&1; then
    echo "[build_web] ERROR: emcc not found. Install/activate emsdk first:" >&2
    echo "  git clone https://github.com/emscripten-core/emsdk.git && cd emsdk" >&2
    echo "  ./emsdk install latest && ./emsdk activate latest && source ./emsdk_env.sh" >&2
    exit 1
fi
echo "[build_web] emcc: $(emcc --version | head -1)"

# ---- 2. stage assets -------------------------------------------------------
bash "${ROOT}/scripts/web_stage_assets.sh" "$STAGE_DIR"

# ---- 3. configure ----------------------------------------------------------
# The emdawnwebgpu port flag differs across emsdk generations; allow override.
WEBGPU_FLAG="${GENESIS_EM_WEBGPU_FLAG:---use-port=emdawnwebgpu}"

emcmake cmake -S "$ROOT" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DGENESIS_BACKEND_WEBGPU=ON \
    -DGENESIS_BUILD_TESTS=OFF \
    -DGENESIS_ENABLE_JS=OFF \
    -DGENESIS_ENABLE_FFMPEG=OFF \
    -DGENESIS_REBUILD_SHADERS=OFF \
    -DGENESIS_ASSET_DIR=/assets \
    -DGENESIS_WEB_STAGE="$STAGE_DIR" \
    -DGENESIS_EM_WEBGPU_FLAG="$WEBGPU_FLAG"

# ---- 4. build --------------------------------------------------------------
cmake --build "$BUILD_DIR" -j"$JOBS"

echo
echo "[build_web] done. Artifacts:"
ls -lh "${BUILD_DIR}"/bin/genesis_demo.* 2>/dev/null || true
echo
echo "Serve with (localhost is a WebGPU secure context; single-threaded build"
echo "needs no COOP/COEP headers):"
echo "  cd \"$BUILD_DIR/bin\" && python3 -m http.server 8080"
echo "  open http://localhost:8080/genesis_demo.html"
