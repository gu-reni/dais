#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -S gateway -B build -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build build -j "${JOBS:-2}"
echo "Run bash scripts/demo.sh for a disposable two-gateway demo."
