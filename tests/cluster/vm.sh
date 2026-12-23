#!/bin/sh
set -eu
insmod /vmxnet3.ko
sleep 1
dev=eth0
suffix=$(cat /sys/class/net/$dev/address | cut -d: -f6)
case "$suffix" in 31|32|33);; *) echo "Bad MAC $suffix";exit 1;; esac
me=192.168.227.$suffix
ip link set $dev up
arping -q -D -c 2 -I "$dev" "$me"
ip addr add "$me/24" dev "$dev"
echo "HOST $me"
mkdir -p /data /mon /tmp
chmod 1777 /tmp
export DAIS_STORE_PASSWORD=$(cat /run-key)
cd /mon
cat > sentinel.conf <<EOF
bind $me 127.0.0.1
port 18562
dir /mon
protected-mode yes
requirepass $DAIS_STORE_PASSWORD
loglevel warning
sentinel monitor dais 192.168.227.31 18561 2
sentinel auth-pass dais $DAIS_STORE_PASSWORD
sentinel down-after-milliseconds dais 2500
sentinel failover-timeout dais 15000
sentinel parallel-syncs dais 1
EOF
redis-server /mon/sentinel.conf --sentinel > /mon/log 2>&1 &
sent=$!
if [ "$suffix" != 33 ];then
cd /data
cat > redis.conf <<EOF
port 18561
bind $me 127.0.0.1
dir /data
protected-mode yes
requirepass $DAIS_STORE_PASSWORD
masterauth $DAIS_STORE_PASSWORD
save ""
appendonly yes
appendfsync everysec
repl-diskless-sync-delay 0
loglevel warning
maxmemory 24mb
maxmemory-policy noeviction
EOF
node=A
if [ "$suffix" = 32 ];then echo 'replicaof 192.168.227.31 18561' >>redis.conf;node=B;fi
redis-server /data/redis.conf >/data/log 2>&1 &
db=$!
echo '{"port":18560,"redis_sentinels":[{"host":"192.168.227.31","port":18562},{"host":"192.168.227.32","port":18562},{"host":"192.168.227.33","port":18562}]}' >gateway.json
DAIS_NODE=$node BIND_ADDRESS=$me gateway gateway.json >/data/gw.log 2>&1 &
gw=$!
fi
export REDISCLI_AUTH="$DAIS_STORE_PASSWORD"
sleep 4
kill -0 "$sent" || { cat /mon/log; exit 1; }
if [ "$suffix" != 33 ];then
 kill -0 "$db" "$gw" || { tail /data/log /data/gw.log;exit 1; }
fi
echo READY
for t in $(seq 1 36); do
 sleep 5
 if [ "$suffix" = 31 ] && [ "$t" = 23 ];then
   echo INJECT_PRIMARY_FAILURE;kill -9 "$db"
 fi
 if [ "$suffix" = 31 ] && [ "$t" = 27 ];then
   echo 'replicaof 192.168.227.32 18561' >>/data/redis.conf
   redis-server /data/redis.conf >>/data/log 2>&1 &
 fi
 echo "tick=$t master=$(redis-cli --raw -p 18562 sentinel get-master-addr-by-name dais|head -1)"
 if [ "$suffix" != 33 ];then redis-cli -p 18561 info replication 2>/dev/null|grep -E '^(role|connected_slaves|master_link_status):' || true; fi
done
tail -8 /mon/log
if [ "$suffix" != 33 ];then tail -3 /data/gw.log;fi
