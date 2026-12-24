#!/usr/bin/env bash
# Disposable loopback-only lab. Commands operate exclusively on children of this shell.
set -euo pipefail
export BIND_ADDRESS=127.0.0.1
gateway=$(realpath "$1")
test -x "$gateway"
unset DAIS_ROUTER_SOCKET DAIS_ROUTER_ROOT DAIS_OBSERVE_PAIR
lab=$(mktemp -d)
cd "$lab"
cleanup() {
  if [[ -n "${router:-}" ]]; then kill -CONT "$router" 2>/dev/null || true; fi
  if [[ -n "${r1:-}" ]]; then kill -CONT "$r1" 2>/dev/null || true; fi
  for child in $(jobs -pr); do kill "$child" 2>/dev/null || true; done
  wait || true
  cd /
  rm -f -- "$lab"/{A.json,B.json,nginx.conf,nginx.pid,router.sock,router.sock.lock}
  rm -f -- "$lab"/r{1,2,3}/route.sock{,.lock}
  rmdir "$lab"/{r1,r2,r3} 2>/dev/null || true
  rmdir "$lab"/{body,proxy,fastcgi,uwsgi,scgi} 2>/dev/null || true
  rmdir "$lab" 2>/dev/null || true
}
trap cleanup EXIT
for port in 18544 18545 18546 18547; do
  if (echo >/dev/tcp/127.0.0.1/"$port") 2>/dev/null; then echo "Port occupied" >&2; exit 1; fi
done
start_store(){
  redis-server --bind 127.0.0.1 --port 18546 --save "" --appendonly no --loglevel warning >&2 &
  store=$!
  sleep .3
  kill -0 "$store"
}
start_store
for n in A:18544 B:18545;do
  printf '{"port":%s,"redis_host":"127.0.0.1","redis_port":18546}\n' "${n#*:}" > "${n%:*}.json"
done
start_router(){
  export DAIS_ROUTER_SOCKET="$lab/router.sock"
  "$(dirname "$gateway")/dais-router" A.json >&2 &
  router=$!
  sleep .35
  kill -0 "$router"
  test -S "$DAIS_ROUTER_SOCKET"
}
start_slot(){
  DAIS_ROUTER_SOCKET="$lab/$1/route.sock" "$(dirname "$gateway")/dais-router" A.json >&2 &
  local pid=$!
  printf -v "$1" '%s' "$pid"
  sleep .25
  kill -0 "$pid"
}
stop_slot(){
  local pid=${!1}
  kill -KILL "$pid"
  wait "$pid" 2>/dev/null || true
  unset "$1"
}
if [[ "${DAIS_TEST_POOL:-0}" = 1 ]];then
  mkdir -m 700 r1 r2 r3
  start_slot r1
  start_slot r2
  export DAIS_ROUTER_ROOT="$lab" DAIS_OBSERVE_PAIR=1
elif [[ "${DAIS_TEST_RPC:-0}" = 1 ]];then start_router;fi
DAIS_NODE=A "$gateway" A.json >/dev/null &
a=$!
DAIS_NODE=B "$gateway" B.json >/dev/null &
b=$!
cat > nginx.conf <<'NG'
daemon off;
pid nginx.pid;
error_log stderr crit;
events {}
http {
  access_log off;
  client_body_temp_path body;
  proxy_temp_path proxy;
  fastcgi_temp_path fastcgi;
  uwsgi_temp_path uwsgi;
  scgi_temp_path scgi;
  upstream pair {
    server 127.0.0.1:18544 max_fails=1 fail_timeout=2s;
    server 127.0.0.1:18545 backup;
  }
  server {
    listen 127.0.0.1:18547;
    location / {
      proxy_pass http://pair;
      proxy_set_header Upgrade $http_upgrade;
      proxy_set_header Connection "upgrade";
      proxy_http_version 1.1;
    }
  }
}
NG
nginx -p "$lab/" -c nginx.conf >&2 &
proxy=$!
sleep .6
kill -0 "$a" "$b" "$proxy"
echo ready
while read -r action;do
  case "$action" in
    pause-r1) kill -STOP "$r1" ;;
    resume-r1) kill -CONT "$r1" ;;
    stop-r1|stop-r2|stop-r3) stop_slot "${action#stop-}" ;;
    start-r1|start-r2|start-r3) start_slot "${action#start-}" ;;
    pause-router) kill -STOP "$router" ;;
    resume-router) kill -CONT "$router" ;;
    stop-router) kill -KILL "$router"; wait "$router" 2>/dev/null || true; unset router ;;
    start-router) start_router ;;
    crash-a) kill -KILL "$a"; wait "$a" 2>/dev/null || true ;;
    stop-store) kill "$store"; wait "$store" ;;
    restart-store) start_store; kill -0 "$b" ;;
    quit) exit 0 ;;
    *) exit 1 ;;
  esac
  echo done
done
