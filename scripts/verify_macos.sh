#!/usr/bin/env bash
# Full local acceptance, including browser WebGPU. Requires the macOS graphics session.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build-macos}"
OUT="${2:-$BUILD/acceptance}"
WEB_BUILD="${3:-$BUILD/web}"
mkdir -p "$OUT"
cmake -S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DGENESIS_BACKEND_OPENGL=ON -DGENESIS_BACKEND_VULKAN=ON \
    -DGENESIS_BACKEND_METAL=ON -DGENESIS_BACKEND_WEBGPU=ON \
    -DGENESIS_BUILD_DEMO=ON -DGENESIS_BUILD_TESTS=ON -DGENESIS_REBUILD_SHADERS=OFF \
    ${GENESIS_WGPU_ROOT:+-DGENESIS_WGPU_ROOT="$GENESIS_WGPU_ROOT"} > "$OUT/configure.log"
cmake --build "$BUILD" --parallel 10 > "$OUT/build.log"
python3 "$ROOT/tools/test_game_packages.py" > "$OUT/package-validation.log"
"$BUILD/bin/genesis_tests" --all-backends > "$OUT/all-tests.log" 2>&1
"$BUILD/bin/genesis_hybrid_bake" --verify "$ROOT/assets/models/DamagedHelmet.glb" \
    "$OUT/DamagedHelmet.gshyb" > "$OUT/bake.log" 2>&1
for backend in gl vulkan metal webgpu; do
    "$BUILD/bin/genesis_demo" --backend "$backend" --headless --selftest > "$OUT/$backend-selftest.log" 2>&1
    for scene in hybrid_rt hybrid_rt-compare hybrid_rt-moved flappy_bird gomoku; do
        args=(--scene "$scene")
        marker="hybrid RT scene:"
        if [[ "$scene" == hybrid_rt-compare ]]; then
            args=(--scene hybrid_rt --hybrid-compare)
        elif [[ "$scene" == hybrid_rt-moved ]]; then
            args=(--scene hybrid_rt --hybrid-center-x -0.7)
        elif [[ "$scene" != hybrid_rt ]]; then
            args=(--package "$ROOT/assets/packages/$scene.gpkg")
            marker="dynamic game package loaded: game=$scene"
        fi
        stem="$OUT/$backend-$scene"
        "$BUILD/bin/genesis_demo" --backend "$backend" "${args[@]}" --no-ui --headless \
            --width 960 --height 540 --fixed-dt 0.016666667 --frames 6 --screenshot "$stem.png" > "$stem.log" 2>&1
        grep -Fq "$marker" "$stem.log"
        grep -Fq '0 errors' "$stem.log"
        test -s "$stem.png"
    done
done
BUILD_DIR="$WEB_BUILD" bash "$ROOT/scripts/build_web.sh" > "$OUT/web-build.log" 2>&1
node "$ROOT/scripts/verify_hybrid_browser.mjs" "$WEB_BUILD/bin" "$OUT"
python3 "$ROOT/scripts/check_hybrid_captures.py" "$OUT"
if [[ "${GENESIS_SKIP_WINDOW_CAPTURE:-0}" != 1 ]]; then
    python3 "$ROOT/scripts/check_macos_windows.py" "$BUILD/bin/genesis_demo" "$OUT"
fi
