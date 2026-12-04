#!/usr/bin/env bash
# Repeatable Linux host verification. Native Metal is intentionally separate.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${1:-$ROOT/build}"
OUT="${2:-$ROOT/artifacts/verification/final}"
mkdir -p "$OUT"
export DISPLAY="${DISPLAY:-:99.0}"
export SDL_AUDIODRIVER=dummy LIBGL_ALWAYS_SOFTWARE=1
if [[ -f /usr/share/vulkan/icd.d/lvp_icd.x86_64.json ]]; then
    export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
    export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json
fi
export LD_LIBRARY_PATH="$ROOT/../deps/prefix/lib:$ROOT/../deps/wgpu-native/lib:${LD_LIBRARY_PATH:-}"
python3 "$ROOT/tests/test_shader_generation.py" > "$OUT/shader_generation.log" 2>&1
"$ROOT/tools/package_games.sh" > "$OUT/package_games.log" 2>&1
python3 "$ROOT/tools/test_game_packages.py" > "$OUT/package_validation.log" 2>&1
"$BUILD/bin/genesis_tests" --no-window > "$OUT/tests_cpu.log" 2>&1
"$BUILD/bin/genesis_tests" > "$OUT/tests_gl_vulkan.log" 2>&1
"$BUILD/bin/genesis_tests" --cross-only > "$OUT/cross_backend.log" 2>&1
if [[ -x "$BUILD/bin/genesis_hybrid_bake" ]]; then
    "$BUILD/bin/genesis_hybrid_bake" --verify "$ROOT/assets/models/DamagedHelmet.glb" \
        "$OUT/DamagedHelmet.gshyb" > "$OUT/hybrid_bake.log" 2>&1
fi
if [[ -f "$ROOT/../deps/wgpu-native/lib/libwgpu_native.so" ]]; then
    export WGPU_BACKEND=vk
    "$BUILD/bin/genesis_tests" --backend webgpu > "$OUT/tests_webgpu.log" 2>&1
fi
for backend in gl vulkan; do
    "$BUILD/bin/genesis_demo" --backend "$backend" --headless --selftest > "$OUT/selftest_${backend}.log" 2>&1
done
if [[ -f "$ROOT/../deps/wgpu-native/lib/libwgpu_native.so" ]]; then
    "$BUILD/bin/genesis_demo" --backend webgpu --headless --selftest > "$OUT/selftest_webgpu.log" 2>&1
fi
backends=(gl vulkan)
[[ -f "$ROOT/../deps/wgpu-native/lib/libwgpu_native.so" ]] && backends+=(webgpu)
for backend in "${backends[@]}"; do
    for scene in animation animation3d particles framegraph hybrid_rt flappy_bird gomoku; do
        "$BUILD/bin/genesis_demo" --backend "$backend" --headless --scene "$scene" \
            --frames 30 --fixed-dt 0.0166667 \
            --screenshot "$OUT/${backend}_${scene}.png" > "$OUT/demo_${backend}_${scene}.log" 2>&1
    done
    for game in flappy_bird gomoku; do
        "$BUILD/bin/genesis_demo" --backend "$backend" --package "$ROOT/assets/packages/${game}.gpkg" \
            --headless --frames 3 --no-ui --width 960 --height 540 \
            --screenshot "$OUT/${backend}_${game}_package.png" > "$OUT/package_${backend}_${game}.log" 2>&1
    done
done
set +e
"$BUILD/bin/genesis_demo" --backend metal --headless --frames 1 > "$OUT/metal_unsupported.log" 2>&1
metal_rc=$?
set -e
if [[ "$(uname -s)" == "Linux" && "$metal_rc" -ne 2 ]]; then
    echo "Expected unsupported Metal exit 2 on Linux, got $metal_rc" >&2
    exit 1
fi
python3 "$ROOT/scripts/compare_captures.py" "$OUT" "$OUT/capture_report.json" > "$OUT/capture_report.log" 2>&1
printf 'Verification artifacts: %s\n' "$OUT"
printf 'Native Metal: run scripts/verify_macos.sh on macOS (NOT RUN here).\n'
