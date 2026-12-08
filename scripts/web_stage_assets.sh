#!/usr/bin/env bash
# ============================================================================
# Genesis Render - stage a minimal asset tree for the Emscripten/WebGPU demo.
#
# The full assets/models directory is ~200 MB (large GLB scans).  The browser
# demo only needs the WebGPU validation model, shared textures (IBL HDR,
# PBR maps), the SDF font, scene JSONs and Lua scripts.  This copies a
# whitelist preserving the assets/ layout so the in-browser MEMFS root
# (GENESIS_ASSET_DIR=/assets) matches desktop.
#
# Usage: scripts/web_stage_assets.sh [dest_dir]   (default: build-web/web-stage)
# ============================================================================
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST_REL="${1:-build-web/web-stage}"
DEST="$(cd "$ROOT" && python3 -c 'import os, sys; print(os.path.abspath(sys.argv[1]))' "$DEST_REL")"
mkdir -p "$DEST/assets"

copy() { # path-relative-to-assets
  local rel="$1"
  if [[ -e "$ROOT/assets/$rel" ]]; then
    mkdir -p "$DEST/assets/$(dirname "$rel")"
    cp -a "$ROOT/assets/$rel" "$DEST/assets/$rel"
  else
    echo "  ! missing asset: $rel" >&2
  fi
}

echo "==> staging web assets into $DEST"

# Fonts (SDF text).
copy fonts/DejaVuSans.ttf

# All shared PBR/IBL textures (the HDR dominates but is required for IBL).
mkdir -p "$DEST/assets/textures"
cp -a "$ROOT/assets/textures/." "$DEST/assets/textures/"

# Scene definitions.
mkdir -p "$DEST/assets/scenes"
cp -a "$ROOT/assets/scenes/." "$DEST/assets/scenes/"

# Lua scripts (the JS/V8 backend is unavailable on web; Lua is built in).
if [[ -d "$ROOT/assets/scripts" ]]; then
  mkdir -p "$DEST/assets/scripts"
  cp -a "$ROOT/assets/scripts/." "$DEST/assets/scripts/"
fi

# Built-in MP3 / WAV tracks and default audio bus layout.
if [[ -d "$ROOT/assets/audio" ]]; then
  mkdir -p "$DEST/assets/audio"
  cp -a "$ROOT/assets/audio/." "$DEST/assets/audio/"
fi

mkdir -p "$DEST/assets/packages"
for game in flappy_bird gomoku; do
  cp "$ROOT/assets/packages/$game.gpkg" "$DEST/assets/packages/"
done

# Models actually referenced by the web showcase scenes.
copy models/webgpu_validation.glb
copy models/genesis_humanoid.glb
copy models/Duck.glb 2>/dev/null || true
# Loaded eagerly by the material-editor preview (DemoApp::initialize).
copy models/DamagedHelmet.glb 2>/dev/null || true

# A couple of tiny procedural fallback GLBs used by generic spawners/tests.
for m in genesis_sphere.glb genesis_cube_textured.gltf genesis_cube_textured.bin; do
  copy "models/$m"
done

echo "==> staged size:"
du -sh "$DEST/assets"
echo "    $DEST/assets -> preload with: --preload-file $DEST/assets@/assets"
