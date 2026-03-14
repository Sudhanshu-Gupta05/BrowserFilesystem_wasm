#!/usr/bin/env bash
# build.sh — Builds the wasm_filesystem WASM target.
#
# Usage:
#   bash scripts/build.sh [release|debug]   (default: release)
#
# Requires:
#   - Emscripten SDK activated (emcc on PATH)
#   - CMake 3.20+
#
# Output:
#   build/<config>/dist/wasm_filesystem.js
#   build/<config>/dist/wasm_filesystem.wasm

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

CONFIG="${1:-release}"
case "${CONFIG}" in
    release|Release) CMAKE_BUILD_TYPE="Release" ;;
    debug|Debug)     CMAKE_BUILD_TYPE="Debug" ;;
    *) echo "Usage: build.sh [release|debug]"; exit 1 ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${CMAKE_BUILD_TYPE}"
DIST_DIR="${BUILD_DIR}/dist"

echo "==> wasm_filesystem build"
echo "    config : ${CMAKE_BUILD_TYPE}"
echo "    output : ${DIST_DIR}"
echo ""

# Verify emscripten is available
if ! command -v emcc &>/dev/null; then
    echo "ERROR: emcc not found. Activate the Emscripten SDK first:"
    echo "  source /path/to/emsdk/emsdk_env.sh"
    exit 1
fi

echo "    emcc   : $(emcc --version | head -1)"

mkdir -p "${BUILD_DIR}"
cd "${BUILD_DIR}"

# Configure
emcmake cmake "${ROOT_DIR}" \
    -G "Ninja" \
    -DCMAKE_BUILD_TYPE="${CMAKE_BUILD_TYPE}" \
    -DBUILD_TESTS=OFF

# Build
cmake --build . --config "${CMAKE_BUILD_TYPE}" -- -j"$(nproc 2>/dev/null || sysctl -n hw.logicalcpu)"

echo ""
echo "==> Build complete"
echo "    $(ls -lh "${DIST_DIR}/wasm_filesystem.js"   2>/dev/null || echo '  wasm_filesystem.js   (not found)')"
echo "    $(ls -lh "${DIST_DIR}/wasm_filesystem.wasm" 2>/dev/null || echo '  wasm_filesystem.wasm (not found)')"
