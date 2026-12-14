#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export FYRE_TCK_DIR="${FYRE_TCK_DIR:-${ROOT_DIR}/../fyre-tck}"
BUILD_DIR="${ROOT_DIR}/build-tck"

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release -DFYRE_BRIDGE_WERROR=ON >/dev/null
cmake --build "${BUILD_DIR}" --parallel >/dev/null
ctest --test-dir "${BUILD_DIR}" --output-on-failure
