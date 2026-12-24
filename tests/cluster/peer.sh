#!/usr/bin/env bash
# Disposable cross-host integration test. Use a private SSH local forward from
# A to B for 18566, and a fresh random lab-only password on stdin.
set -euo pipefail
umask 077
role=${1:?A or B}
case "$role" in A) port=18564;; B) port=18565;; *) exit 2;; esac
bin=$(realpath "${2:-build}")
test -x "$bin/gateway"
test -x "$bin/dais-router"
read -r secret
[[ "$secret" =~ ^[a-f0-9]{48}$ ]]
dir=$(mktemp -d)
cd "$dir"
finish(){
  for p in $(jobs -pr);do kill "$p" 2>/dev/null || true;done
  wait || true
  cd /
  rm -f -- "$dir"/{router.sock,router.sock.lock,lab.json,redis.conf,redis.log,err.log}
  rmdir "$dir" || true
}
trap finish EXIT
trap 'exit 1' HUP INT TERM
if (echo >/dev/tcp/127.0.0.1/$port) 2>/dev/null;then exit 1;fi
if [[ "$role" == B ]];then
  if (echo >/dev/tcp/127.0.0.1/18566) 2>/dev/null;then exit 1;fi
  printf 'port 18566\nbind 127.0.0.1\nrequirepass %s\nsave ""\nappendonly no\nmaxmemory 16mb\nmaxmemory-policy noeviction\n' "$secret" > redis.conf
  redis-server "$dir/redis.conf" >redis.log 2>&1 &
  db=$!
  sleep .5
  kill -0 "$db"
fi
export REDISCLI_AUTH="$secret" DAIS_STORE_PASSWORD="$secret"
export DAIS_NODE="$role" BIND_ADDRESS=127.0.0.1 DAIS_ROUTER_SOCKET="$dir/router.sock"
test "$(redis-cli -p 18566 ping)" = PONG
printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18566}\n' "$port" > lab.json
start(){
  "$bin/dais-router" lab.json >/dev/null 2>>err.log &
  router=$!
  for _ in {1..40};do
    kill -0 "$router"
    if [[ -S "$DAIS_ROUTER_SOCKET" ]];then return 0;fi
    sleep .1
  done
  return 1
}
start
"$bin/gateway" lab.json >/dev/null 2>>err.log &
gw=$!
sleep 1.5
kill -0 "$gw"
echo "ready $role"
while read -r cmd;do
  case "$cmd" in
    stop-router) kill -KILL "$router"; wait "$router" 2>/dev/null || true; rm -f -- "$DAIS_ROUTER_SOCKET";;
    start-router) start;;
    stats) redis-cli --raw -p 18566 pubsub numsub dais:notify:public dais:notify:mail:A dais:notify:mail:B | paste -sd, -; continue;;
    quit) exit 0;;
    *) exit 2;;
  esac
  echo done
done
