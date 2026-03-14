#!/usr/bin/env bash
# run.sh — Start the wasm_filesystem browser demo.
#
# Usage:
#   bash run.sh            # JS demo (no WASM binary needed)
#   bash run.sh --wasm     # Full WASM build then serve
#   bash run.sh --port 8080
#
# Prerequisites:
#   - Node.js 18+
#   - npm
#   - (for --wasm only) Emscripten SDK active: source /path/to/emsdk/emsdk_env.sh

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PORT=5173
BUILD_WASM=0

# ── Parse arguments ────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --wasm)   BUILD_WASM=1 ;;
        --port)   PORT="$2"; shift ;;
        -h|--help)
            echo "Usage: bash run.sh [--wasm] [--port PORT]"
            echo ""
            echo "  (no flags)   Start the JS memfs demo — no emcc needed"
            echo "  --wasm       Build the C++ WASM module first, then serve"
            echo "  --port N     Use port N instead of 5173"
            exit 0 ;;
        *) echo "Unknown option: $1"; exit 1 ;;
    esac
    shift
done

cd "${ROOT_DIR}"

# ── 1. Install JS dependencies ─────────────────────────────────────
if [[ ! -d node_modules ]]; then
    echo "==> Installing dependencies (npm install)..."
    npm install
else
    echo "==> Dependencies already installed"
fi

# ── 2. (Optional) Build the WASM binary ────────────────────────────
if [[ $BUILD_WASM -eq 1 ]]; then
    echo ""
    echo "==> Building C++ WASM module..."

    if ! command -v emcc &>/dev/null; then
        echo ""
        echo "ERROR: emcc not found."
        echo "  Install Emscripten and run:"
        echo "    source /path/to/emsdk/emsdk_env.sh"
        echo "  Then re-run:  bash run.sh --wasm"
        exit 1
    fi

    bash scripts/build.sh release
    echo ""
    echo "==> WASM build done"
fi

# ── 3. Type-check ──────────────────────────────────────────────────
echo ""
echo "==> Type-checking TypeScript..."
if npx tsc --noEmit 2>&1; then
    echo "    TypeScript: OK"
else
    echo ""
    echo "ERROR: TypeScript type errors found (see above)."
    exit 1
fi

# ── 4. Launch Vite dev server ──────────────────────────────────────
echo ""
echo "==> Starting Vite dev server on port ${PORT}..."
echo ""
echo "    URL  : http://localhost:${PORT}"
echo "    Mode : $([ $BUILD_WASM -eq 1 ] && echo 'Full WASM + JS demo' || echo 'JS memfs demo (no WASM binary)')"
echo ""
echo "    Required browser headers:"
echo "      Cross-Origin-Opener-Policy:   same-origin"
echo "      Cross-Origin-Embedder-Policy: require-corp"
echo ""
echo "    Press Ctrl+C to stop the server."
echo ""

npx vite --port "${PORT}"
