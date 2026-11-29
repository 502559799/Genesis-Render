#!/usr/bin/env bash
# Native macOS / Metal acceptance. This script is intentionally not a Linux
# emulation: swapchain presentation and Metal validation require Apple tools.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "Metal native verification requires macOS/Xcode; current host is $(uname -s)." >&2
    exit 2
fi
BUILD="${1:-$ROOT/build-macos}"
OUT="${2:-$ROOT/artifacts/verification/macos}"
mkdir -p "$OUT"
export MTL_DEBUG_LAYER=1 MTL_SHADER_VALIDATION=1
cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DGENESIS_BACKEND_OPENGL=ON -DGENESIS_BACKEND_VULKAN=ON \
    -DGENESIS_BACKEND_METAL=ON -DGENESIS_REBUILD_SHADERS=OFF \
    -DGENESIS_BUILD_TESTS=ON -DGENESIS_BUILD_DEMO=ON \
    > "$OUT/configure.log" 2>&1
cmake --build "$BUILD" --parallel > "$OUT/build.log" 2>&1
"$BUILD/bin/genesis_tests" --no-window > "$OUT/tests_cpu.log" 2>&1
"$BUILD/bin/genesis_tests" --backend metal > "$OUT/tests_metal.log" 2>&1
"$BUILD/bin/genesis_demo" --backend metal --headless --selftest > "$OUT/selftest_metal.log" 2>&1
for scene in animation animation3d particles framegraph; do
    "$BUILD/bin/genesis_demo" --backend metal --validation --headless \
        --scene "$scene" --frames 120 \
        --screenshot "$OUT/metal_${scene}.png" > "$OUT/demo_${scene}.log" 2>&1
done
if [[ "${RUN_OTHER_BACKENDS:-0}" == "1" ]]; then
    for backend in gl vulkan; do
        "$BUILD/bin/genesis_tests" --backend "$backend" > "$OUT/tests_${backend}.log" 2>&1 || true
        "$BUILD/bin/genesis_demo" --backend "$backend" --headless --selftest > "$OUT/selftest_${backend}.log" 2>&1 || true
    done
fi
cat <<EOF
Automated Metal/offscreen commands finished. Logs and PNGs: $OUT

Required visible-swapchain acceptance (not proven by offscreen captures):
  $BUILD/bin/genesis_demo --backend metal --validation --scene animation3d --frames 300 --screenshot "$OUT/metal_visible_animation3d.png"
  $BUILD/bin/genesis_demo --backend metal --validation --scene particles --frames 300 --screenshot "$OUT/metal_visible_particles.png"
While these run, verify non-black presentation, live UI, resize, minimize/restore,
300+ frames without validation errors, and clean shutdown. Use macOS screencapture
for an additional window-level screenshot; offscreen saveScreenshot alone does
not validate CAMetalLayer presentation.
EOF
