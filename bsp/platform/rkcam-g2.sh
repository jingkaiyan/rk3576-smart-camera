#!/bin/sh
# Only collect from an already instrumented service. No service/clock changes.
set -eu
umask 077
test "$#" = 3 || { echo 'usage: rkcam-g2.sh NEW_ABSOLUTE_DIR SECONDS VIDEO_MINOR' >&2; exit 2; }
out=$1
secs=$2
minor=$3
case "$out" in /*) ;; *) exit 2;; esac
for n in "$secs" "$minor"; do case "$n" in ''|*[!0-9]*) exit 2;; esac; done
test "$secs" -ge 2 && test "$secs" -le 60
test "$(id -u)" = 0
test -r "/sys/class/video4linux/video$minor/name"
tools=$(CDPATH='' cd "$(dirname "$0")" && pwd)
PATH="$tools:/opt/rk3576/bin:$PATH"
trace=/sys/kernel/tracing/events
mkdir "$out"
cat /proc/sys/kernel/random/boot_id > "$out/boot"
pids=$(pidof dma_capture_service stream_service || :)
test -n "$pids" || { echo 'no camera process' >&2; exit 1; }
printf '%s\n' "$pids" > "$out/pids"
sample_bpf(){
    cd "$tools"
    test -x ./camera_latency && test -r ./camera_latency.bpf.o || return 1
    for event in v4l2_qbuf v4l2_dqbuf; do
        format=$trace/v4l2/$event/format
        grep -q 'minor;.*offset:8;' "$format" || return 1
        grep -q 'index;.*offset:12;' "$format" || return 1
    done
    grep -q 'irq;.*offset:8;' "$trace/irq/irq_handler_entry/format" || return 1
    grep -q 'pid;.*offset:24;' "$trace/sched/sched_wakeup/format" || return 1
    grep -q 'next_pid;.*offset:56;' "$trace/sched/sched_switch/format" || return 1
    irq(){ awk -v pat="$1" -v which="$2" '$1~/^[0-9]+:$/ && $0~pat && ++n==which {sub(":","",$1);print $1;exit}' /proc/interrupts; }
    K7_MINOR=$minor
    K7_CIF=$(irq rkcifhw 1)
    K7_NPU0=$(irq '\.npu' 1)
    K7_NPU1=$(irq '\.npu' 2)
    test -n "$K7_CIF" && test -n "$K7_NPU0" && test -n "$K7_NPU1" || return 1
    export K7_MINOR K7_CIF K7_NPU0 K7_NPU1
    K7_BLOCK_TRACE=1
    for name in block_rq_issue block_rq_complete block_rq_requeue; do
        test -r "$trace/block/$name/format" || K7_BLOCK_TRACE=0
    done
    export K7_BLOCK_TRACE
    echo "block_trace=$K7_BLOCK_TRACE"
    echo "minor=$minor cif=$K7_CIF npu=$K7_NPU0,$K7_NPU1"
    set --
    for pid in $pids; do
        for task in /proc/"$pid"/task/*; do
            test -d "$task" && set -- "$@" "${task##*/}"
        done
    done
    test "$#" -gt 0 || return 1
    ./camera_latency "$secs" "$@"
}
kernel(){
    set -- "$out/kernel" "$secs" "$minor"
    if test -d "$trace/rkisp_pipeline/rkisp_frame_stage"; then set -- "$@" --isp-stages; fi
    sh "$tools/capture-camera-trace.sh" "$@"
}
run(){
    label=$1; shift
    if "$@" > "$out/$label.log" 2>&1; then echo ok > "$out/$label.status"
    else echo unavailable > "$out/$label.status"; fi
}
memory(){
    set --
    for id in $(pidof dma_capture_service stream_service monitor_service video_ui camera_substreams || :); do
        set -- "$@" --pid "$id"
    done
    test "$#" -gt 0 || return 1
    "$tools/rkcam-memstat" --objects --samples 3 --interval-ms "$((secs*500))" "$@"
}
run memory memory &
m=$!
# Optional vendor debugfs view. Emit no object names or addresses.
objects(){
    test -r /sys/kernel/debug/dma_buf/bufinfo || return 1
    awk '
    /^size/ { if ($1!="size" || $4!="count" || $6!="ino") exit 2; header=1 }
    /^[0-9]/ && header && $6~/^[0-9]+$/ {
        size=$1+0; refs=$4+0; exporter=$5; inode=$6+0; dev=""; active=1; next
    }
    /^Total [0-9]+ devices attached/ && active {
        print inode,size,refs,exporter,(dev==""?"-":dev)
        active=0; n++; next
    }
    active && NF==1 && $1~/^[a-zA-Z0-9._:-]+$/ {dev=dev (dev==""?"":",") $1}
    END {if(!n || active) exit 1}
    ' /sys/kernel/debug/dma_buf/bufinfo
}
run objects objects & obj=$!
run kernel kernel &
k=$!
run bpf sample_bpf &
b=$!
perf_bin=$(command -v perf || echo /opt/rk3576/bin/perf)
run perf "$perf_bin" stat -e task-clock,context-switches,page-faults -p "$(echo "$pids"|tr ' ' ,)" sleep "$secs" &
p=$!
run frames rkcam-trace --duration "$((secs+4))" --socket "${K7_FRAME_TRACE:-/run/rkcam-trace.sock}" --output "$out/frames.rkt"
wait "$k" "$b" "$p" "$m" "$obj"
for label in frames kernel perf bpf memory objects; do echo "$label $(cat "$out/$label.status")"; done
test "$(cat "$out/frames.status")" = ok
