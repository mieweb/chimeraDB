#!/usr/bin/env bash
# Build the chimera-lite wasm PoC and serve it on http://localhost:${1:-8765}
set -euo pipefail
cd "$(dirname "$0")"

./build.sh
exec python3 -m http.server "${1:-8765}"
