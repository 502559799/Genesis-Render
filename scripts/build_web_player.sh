#!/usr/bin/env bash
# ============================================================================
# Genesis Render - Build Generic WebGPU .gpkg Browser Player (Emscripten)
#
# Produces lightweight zero-recompile browser runtime artifacts under:
#   <build-dir>/bin/genesis_web_player.{html,js,wasm,data}
#
# Once built, ANY Genesis AI-generated game (.gpkg) can be published to the
# web in milliseconds with zero C++ recompilation:
#   python3 tools/genesis_cli.py export-web /path/to/game -o /path/to/web_dist
# ============================================================================
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-${ROOT}/build-web}"
STAGE_DIR="${WEB_PLAYER_STAGE_DIR:-${BUILD_DIR}/web-player-stage}"
JOBS="${JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"

if ! command -v emcc >/dev/null 2>&1; then
    for candidate in \
        "${EMSDK:-}" \
        "${HOME}/emsdk" \
        "${ROOT}/../deps/emsdk" \
        "${ROOT}/../../deps/emsdk" \
        "${HOME}/Downloads/deps/emsdk" \
        "/opt/emsdk"; do
        if [[ -n "$candidate" && -f "$candidate/emsdk_env.sh" ]]; then
            # shellcheck disable=SC1090
            source "$candidate/emsdk_env.sh" >/dev/null 2>&1 || true
            break
        fi
    done
fi
if ! command -v emcc >/dev/null 2>&1; then
    echo "[build_web_player] ERROR: emcc not found. Install/activate emsdk first." >&2
    exit 1
fi
echo "[build_web_player] emcc: $(emcc --version | head -1)"

# Stage minimal runtime assets (~350 KB: SDF font + default audio bus layout)
rm -rf "$STAGE_DIR/assets"
mkdir -p "$STAGE_DIR/assets/fonts" "$STAGE_DIR/assets/audio"
if [[ -f "$ROOT/assets/fonts/DejaVuSans.ttf" ]]; then
    cp "$ROOT/assets/fonts/DejaVuSans.ttf" "$STAGE_DIR/assets/fonts/"
fi
if [[ -f "$ROOT/assets/audio/default_bus_layout.json" ]]; then
    cp "$ROOT/assets/audio/default_bus_layout.json" "$STAGE_DIR/assets/audio/"
fi

WEBGPU_FLAG="${GENESIS_EM_WEBGPU_FLAG:---use-port=emdawnwebgpu}"

emcmake cmake -S "$ROOT" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DGENESIS_BACKEND_WEBGPU=ON \
    -DGENESIS_BUILD_TESTS=OFF \
    -DGENESIS_BUILD_TOOLS=ON \
    -DGENESIS_ENABLE_JS=OFF \
    -DGENESIS_ENABLE_FFMPEG=OFF \
    -DGENESIS_REBUILD_SHADERS=OFF \
    -DGENESIS_ASSET_DIR=/assets \
    -DGENESIS_WEB_PLAYER_STAGE="$STAGE_DIR" \
    -DGENESIS_EM_WEBGPU_FLAG="$WEBGPU_FLAG"

cmake --build "$BUILD_DIR" --target GenesisWebPlayer -j"$JOBS"

echo
echo "[build_web_player] done. Artifacts:"
ls -lh "${BUILD_DIR}"/bin/genesis_web_player.* 2>/dev/null || true
