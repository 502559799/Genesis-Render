#!/usr/bin/env bash
# Rebuild and validate both backend-neutral built-in game packages.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
python3 "$ROOT/tools/genesis_pack.py" build "$ROOT/assets/packages/flappy_bird_src" \
    -o "$ROOT/assets/packages/flappy_bird.gpkg" --level 9
python3 "$ROOT/tools/genesis_pack.py" build "$ROOT/assets/packages/gomoku_src" \
    -o "$ROOT/assets/packages/gomoku.gpkg" --level 9
python3 "$ROOT/tools/genesis_pack.py" validate "$ROOT/assets/packages/flappy_bird.gpkg"
python3 "$ROOT/tools/genesis_pack.py" validate "$ROOT/assets/packages/gomoku.gpkg"
