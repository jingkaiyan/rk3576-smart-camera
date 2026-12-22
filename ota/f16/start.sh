#!/bin/bash
set -euo pipefail
umask 077
export PYTHONDONTWRITEBYTECODE=1
exec 9>launch.lock
flock -n 9
if [ -f server.pid ];then
 pid=$(cat server.pid)
 if [ "$(readlink /proc/$pid/cwd || true)" = "$PWD" ] && kill -0 "$pid" 2>/dev/null;then
    echo "Already running"; exit 1
 fi
fi
nohup python3 release.py serve >>server.log 2>&1 </dev/null 9>&- &
pid=$!
echo "$pid" >server.pid
for i in {1..40};do
 kill -0 "$pid"
 if ss -ltnp 'sport = :38878' |grep -F "pid=$pid," >/dev/null;then
    echo "READY pid=$pid"
    exit 0
 fi
 sleep 0.5
done
echo "not ready" >&2
exit 1
