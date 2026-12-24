#!/usr/bin/env bash
# Disposable local demo, with no dependency on an existing Redis installation's data.
set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
bin=$(realpath "${1:-build}")
test -x "$bin/gateway" && test -x "$bin/dais-router" || { echo "Run bash scripts/build.sh first" >&2; exit 1; }
unset DAIS_ROUTER_SOCKET DAIS_ROUTER_ROOT
for port in 18435 18436 18437;do
  if (echo >/dev/tcp/127.0.0.1/"$port") 2>/dev/null;then echo "Port $port occupied" >&2;exit 1;fi
done
dir=$(mktemp -d)
cd "$dir"
cleanup(){
  for pid in $(jobs -pr);do kill "$pid" 2>/dev/null || true;done
  wait || true
  cd /
  rm -f -- "$dir"/{A.json,B.json,redis.conf} "$dir"/r{1,2}/route.sock{,.lock}
  rmdir "$dir"/r{1,2} "$dir" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 0' INT TERM HUP
export BIND_ADDRESS=127.0.0.1 DAIS_OBSERVE_PAIR=1
DAIS_STORE_PASSWORD=$(od -An -N24 -tx1 /dev/urandom | tr -d '[:space:]')
export DAIS_STORE_PASSWORD
printf 'port 18437\nbind 127.0.0.1\nsave ""\nappendonly no\nrequirepass %s\n' "$DAIS_STORE_PASSWORD" >redis.conf
redis-server "$dir/redis.conf" --loglevel warning &
store=$!
sleep .5
kill -0 "$store"
for pair in A:18436 B:18435;do
  printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18437}\n' "${pair#*:}" >"${pair%:*}.json"
done
for slot in r1 r2;do
  mkdir "$slot"
  DAIS_ROUTER_SOCKET="$dir/$slot/route.sock" "$bin/dais-router" A.json &
done
export DAIS_ROUTER_ROOT="$dir"
for name in A B;do DAIS_NODE="$name" "$bin/gateway" "$name.json" & done
sleep 1
test "$(jobs -pr|wc -l)" = 5
echo 'A http://127.0.0.1:18436/   B http://127.0.0.1:18435/   Ctrl+C to stop'
wait -n
