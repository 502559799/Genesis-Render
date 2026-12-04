#!/usr/bin/env bash
# Install the pinned SPIR-V -> WGSL translator used by build_shaders.py.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$(cd "$ROOT/.." && pwd)/deps"
VERSION="${NAGA_VERSION:-22.0.0}"
if ! command -v cargo >/dev/null 2>&1; then
    echo "cargo is required (https://rustup.rs or your platform package manager)" >&2
    exit 1
fi
cargo install naga-cli --version "$VERSION" --locked --root "$DEPS/naga"
NAGA="$DEPS/naga/bin/naga"
if [[ ! -x "$NAGA" ]]; then
    echo "naga installation did not produce $NAGA" >&2
    exit 1
fi
"$NAGA" --version
echo "Naga installed: $NAGA"
