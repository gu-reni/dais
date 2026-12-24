#!/usr/bin/env bash
# Single gateway with an existing Redis. Never stop another gateway by process name.
set -euo pipefail
cd "$(dirname "$0")/.."
exe=build/gateway
if [[ ! -x "$exe" ]];then exe=gateway/build/gateway;fi
test -x "$exe" || { echo 'Run bash scripts/build.sh first' >&2;exit 1; }
export BIND_ADDRESS=${BIND_ADDRESS:-127.0.0.1}
exec "$exe" "${1:-gateway/config.json}"
