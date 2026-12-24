#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
umask 077
log=$(mktemp "${TMPDIR:-/tmp}/dais-gateway.XXXXXX.log")
nohup bash scripts/run.sh "$@" >"$log" 2>&1 </dev/null &
pid=$!
sleep 1
if ! kill -0 "$pid" 2>/dev/null;then echo "Gateway exited. See $log" >&2;exit 1;fi
echo "Gateway PID $pid. Log $log"
