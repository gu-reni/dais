#!/usr/bin/env bash
# Disposable loopback Redis only. CLIENT KILL below targets our private socket.
set -euo pipefail
exe=$(realpath "$1")
test -x "$exe"
here=$(cd "$(dirname "$0")" && pwd)
unset DAIS_ROUTER_SOCKET DAIS_ROUTER_ROOT DAIS_OBSERVE_PAIR
tmp=$(mktemp -d)
cd "$tmp"
cleanup(){
  for p in $(jobs -pr);do kill "$p" 2>/dev/null || true; done
  wait || true
  cd /
  rm -f -- "$tmp"/{A.json,B.json,A.log,B.log,redis.log,control.sock,router.sock,router.sock.lock}
  rm -f -- "$tmp"/r{1,2}/route.sock{,.lock}
  rmdir "$tmp"/r{1,2} 2>/dev/null || true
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
if [[ "${DAIS_TEST_POOL:-0}" = 1 ]];then
  export DAIS_ROUTER_ROOT="$tmp" DAIS_OBSERVE_PAIR=1
  printf '{"redis_host":"127.0.0.1","redis_port":18556,"port":18554}\n' > A.json
  for slot in r1 r2;do
    mkdir -m 700 "$slot"
    DAIS_ROUTER_SOCKET="$tmp/$slot/route.sock" "$(dirname "$exe")/dais-router" A.json >&2 &
    router=$!
    sleep .3
    kill -0 "$router"
  done
fi
for pair in A:18554 B:18555;do
  name=${pair%:*}
  printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18556}\n' "${pair#*:}" > "$name.json"
  if [[ "${DAIS_TEST_POOL:-0}" != 1 && "${DAIS_TEST_RPC:-0}" = 1 && "$name" = A ]];then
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
if [[ "${2:-compare}" = burst ]];then
  node "$here/burst.cjs"
else
  node "$here/latency.cjs" "${2:-compare}"
fi
