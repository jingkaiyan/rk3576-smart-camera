#!/bin/sh
set -eu
# Pass the vision PID and duration in seconds. Requires K7_AI_STATS=1.
export LC_ALL=C
p=${1:?vision PID required}
s=${2:-60}
unit=rk3576-camera-monitor
id=$(systemctl show "$unit" -p InvocationID --value)
log(){ journalctl "_SYSTEMD_INVOCATION_ID=$id" -o cat --no-pager; }
case "$p" in ""|*[!0-9]*) exit 2;; esac
case "$s" in ""|*[!0-9]*) exit 2;; esac
test "$s" -ge 5
test "$s" -le 180
test -f /proc/$p/status
set -- $(log|sed -n 's/^thread_policy tid=\([0-9]*\) role=npu-.*affinity_error=0 nice_error=0.*/\1/p'|while read t; do
 test -e "/proc/$p/task/$t/status" && echo "$t"
done|tail -n 2)
test "$#" = 2
sha256sum "/proc/$p/exe"
echo PID "$p" TIDS "$@"
tr=/sys/kernel/tracing/instances/k7-ai-ab
mkdir "$tr"
ev=$tr/events/sched/sched_migrate_task
trap 'echo 0 >"$ev/enable"; rmdir "$tr"' EXIT
echo 1024 >"$tr/buffer_size_kb"
echo "pid == $1 || pid == $2" >"$ev/filter"
snap(){
 echo "$1"
 cat /run/rk3576-monitor/encoder.progress;echo
 grep -E 'ErrCnt|Output ' /proc/rkisp-vir2
 grep -oE '"(frame|expired|ipcGaps|rate)":[0-9]+' /run/rk3576-monitor/people.json|tr '\n' ' ';echo
}
snap START
echo 1 >"$ev/enable"
/opt/rk3576/bin/perf stat -x, -t "$1,$2" -e task-clock,cpu-migrations,context-switches,cycles,instructions,cache-references,cache-misses sleep "$s" 2>&1
echo 0 >"$ev/enable"
snap END
grep 'overrun:' "$tr"/per_cpu/cpu*/stats
awk "/sched_migrate_task:/" "$tr/trace"
log|grep '^event=ai_budget'
test -e "/proc/$p/task/$1/status" && test -e "/proc/$p/task/$2/status"

