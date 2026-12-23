#!/usr/bin/env bash
# Disposable loopback-only lab. Commands operate exclusively on children of this shell.
set -euo pipefail
export BIND_ADDRESS=127.0.0.1
gateway=$(realpath "$1")
test -x "$gateway"
lab=$(mktemp -d)
cd "$lab"
cleanup() {
  for child in $(jobs -pr); do kill "$child" 2>/dev/null || true; done
  wait || true
  cd /
  rm -f -- "$lab"/{A.json,B.json,nginx.conf,nginx.pid}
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
    crash-a) kill -KILL "$a"; wait "$a" 2>/dev/null || true ;;
    stop-store) kill "$store"; wait "$store" ;;
    restart-store) start_store; kill -0 "$b" ;;
    quit) exit 0 ;;
    *) exit 1 ;;
  esac
  echo done
done
