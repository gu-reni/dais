#!/usr/bin/env bash
# Disposable loopback Redis only. CLIENT KILL below targets our private socket.
set -euo pipefail
exe=$(realpath "$1")
test -x "$exe"
here=$(cd "$(dirname "$0")" && pwd)
unset DAIS_ROUTER_SOCKET
tmp=$(mktemp -d)
cd "$tmp"
cleanup(){
  for p in $(jobs -pr);do kill "$p" 2>/dev/null || true; done
  wait || true
  cd /
  rm -f -- "$tmp"/{A.json,B.json,A.log,B.log,redis.log,control.sock,router.sock,router.sock.lock}
  rmdir "$tmp" || true
}
trap cleanup EXIT
for port in 18554 18555 18556;do
  if (echo >/dev/tcp/127.0.0.1/$port) 2>/dev/null;then echo "Port busy" >&2;exit 1;fi
done
redis-server --bind 127.0.0.1 --port 18556 --unixsocket "$tmp/control.sock" \
  --unixsocketperm 700 --save "" --appendonly no >redis.log 2>&1 &
store=$!
sleep .35
kill -0 "$store"
export BIND_ADDRESS=127.0.0.1
for pair in A:18554 B:18555;do
  name=${pair%:*}
  printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18556}\n' "${pair#*:}" > "$name.json"
  if [[ "${DAIS_TEST_RPC:-0}" = 1 && "$name" = A ]];then
    export DAIS_ROUTER_SOCKET="$tmp/router.sock"
    "$(dirname "$exe")/dais-router" A.json >&2 &
    router=$!
    sleep .35
    kill -0 "$router"
    test -S "$DAIS_ROUTER_SOCKET"
  fi
  DAIS_NODE=$name "$exe" "$name.json" >"$name.log" 2>&1 &
  p=$!
  sleep .25
  kill -0 "$p"
done
node "$here/latency.cjs" "${2:-compare}"
