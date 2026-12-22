#!/bin/bash
set -eo pipefail
cd /run/a2
t=/sys/kernel/tracing/events
grep -q "minor;.*offset:8;" "$t/v4l2/v4l2_qbuf/format"
grep -q "index;.*offset:12;" "$t/v4l2/v4l2_dqbuf/format"
grep -q "irq;.*offset:8;" "$t/irq/irq_handler_entry/format"
grep -q "50:.*27700000.npu" /proc/interrupts
grep -q 'minor;.*offset:8;' "$t/v4l2/v4l2_dqbuf/format"
grep -q 'index;.*offset:12;' "$t/v4l2/v4l2_qbuf/format"
grep -q 'pid;.*offset:24;' "$t/sched/sched_wakeup/format"
grep -q 'next_pid;.*offset:56;' "$t/sched/sched_switch/format"
grep -q '83:.*rkcifhw' /proc/interrupts
grep -q '51:.*27700000.npu' /proc/interrupts
test "$(cat /sys/class/video4linux/video51/name)" = rkisp_mainpath
p=$(pidof video_ui)
tids=()
for pid in "$p" $(pidof dma_capture_service) $(pidof uhd_encoder_probe); do
    for dir in /proc/$pid/task/*; do tids+=("${dir##*/}"); done
done
./camera_latency 15 "${tids[@]}" &
monitor=$!
/opt/rk3576/bin/perf stat -e task-clock,context-switches -p "$p" sleep 15
wait "$monitor"
/opt/rk3576/bin/perf record -F 99 -g -p "$p" -o perf.data -- sleep 4
/opt/rk3576/bin/perf report -i perf.data --stdio --no-children -g none --percent-limit 1 2>/dev/null | sed -n '/%/p' | head -n 12 | cut -c1-160 || :
