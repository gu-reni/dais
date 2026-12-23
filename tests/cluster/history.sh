#!/bin/bash
set -eu
cd "$(mktemp -d)"
export BIND_ADDRESS=127.0.0.1
for port in 18544 18545 18546;do
 if (echo >/dev/tcp/127.0.0.1/$port) 2>/dev/null;then exit 1;fi
done
trap 'for p in $(jobs -pr);do kill "$p" 2>/dev/null || true;done;wait || true' EXIT
start(){
 redis-server --port 18546 --bind 127.0.0.1 --save "" --appendonly yes --appendfsync everysec >/dev/null &
 r=$!
 sleep .4;kill -0 $r
}
start
for n in A:18544 B:18545;do
 echo "{\"port\":${n#*:},\"redis_host\":\"127.0.0.1\",\"redis_port\":18546}" > "${n%:*}.json"
 DAIS_NODE=${n%:*} "$1" "${n%:*}.json" >/dev/null &
done
sleep .6
echo ready
read -r action
test "$action" = restart
sleep 1.5
kill -9 "$r"
wait "$r" 2>/dev/null || true
sleep 1
start
sleep 5
echo restarted
read -r end || :
