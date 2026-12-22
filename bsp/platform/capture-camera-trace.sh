#!/bin/sh
# Capture existing kernel events in a private instance; never restart the camera.
set -eu
umask 077

if [ "$#" -lt 3 ] || [ "$#" -gt 4 ]; then
    echo 'Usage: capture-camera-trace.sh OUTPUT_DIR SECONDS VIDEO_MINOR [--isp-stages]' >&2
    exit 2
fi
output=$1
seconds=$2
minor=$3
isp_stages=false
if [ "$#" -eq 4 ]; then
    test "$4" = --isp-stages
    test -d /sys/kernel/tracing/events/rkisp_pipeline/rkisp_frame_stage
    isp_stages=true
fi
for value in "$seconds" "$minor"; do
    case "$value" in ''|*[!0-9]*) echo 'Numeric arguments required' >&2; exit 2;; esac
done
test "$seconds" -ge 1 && test "$seconds" -le 60
test "$(id -u)" = 0
test -f "/sys/class/video4linux/video$minor/name"

trace=/sys/kernel/tracing
instance=$trace/instances/rk3576-camera-$$
mkdir "$output"
mkdir "$instance"
cleanup()
{
    echo 0 > "$instance/tracing_on"
    echo 0 > "$instance/events/enable"
    rmdir "$instance"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

echo 0 > "$instance/tracing_on"
echo mono > "$instance/trace_clock"
grep -q '\[mono\]' "$instance/trace_clock"
echo 1024 > "$instance/buffer_size_kb"
# Thread names are not unique. Discover the actual DQBUF caller for this node.
echo "minor == $minor" > "$instance/events/v4l2/v4l2_dqbuf/filter"
echo 1 > "$instance/events/v4l2/v4l2_dqbuf/enable"
echo 1 > "$instance/tracing_on"
sleep 1
echo 0 > "$instance/tracing_on"
cat "$instance/trace" > "$output/discovery.trace"
set -- $(sed -n '/v4l2_dqbuf:/s/.*-\([0-9][0-9]*\)[ ]*\[.*/\1/p' "$output/discovery.trace" | sort -u)
if [ "$#" -ne 1 ]; then
    echo 'Expected one actual capture thread; camera stopped or node has multiple consumers' >&2
    exit 1
fi
tid=$1
tgid=$(awk '/^Tgid:/ {print $2}' "/proc/$tid/status")
test -n "$tgid"
echo > "$instance/trace"
for event in vb2_buf_done vb2_dqbuf; do
    echo 'type == 9 || type == 1' > "$instance/events/vb2/$event/filter"
    echo 1 > "$instance/events/vb2/$event/enable"
done
for event in v4l2_dqbuf v4l2_qbuf; do
    echo "minor == $minor" > "$instance/events/v4l2/$event/filter"
    echo 1 > "$instance/events/v4l2/$event/enable"
done
if [ "$isp_stages" = true ]; then
    echo 1 > "$instance/events/rkisp_pipeline/rkisp_frame_stage/enable"
    cat "$instance/events/rkisp_pipeline/rkisp_frame_stage/format" > "$output/isp-event-format.txt"
fi
echo "pid == $tid" > "$instance/events/sched/sched_wakeup/filter"
echo "prev_pid == $tid || next_pid == $tid" > "$instance/events/sched/sched_switch/filter"
echo 1 > "$instance/events/sched/sched_wakeup/enable"
echo 1 > "$instance/events/sched/sched_switch/enable"

for drm in drm_vblank_event drm_vblank_event_queued drm_vblank_event_delivered; do
    if test -e "$instance/events/drm/$drm/enable"; then
        echo 1 > "$instance/events/drm/$drm/enable"
    fi
done
irq_filter=
for irq in $(awk '/rkcifhw|rkisp_hw|rkvenc|vepu/ {gsub(":", "", $1); print $1}' /proc/interrupts); do
    irq_filter="${irq_filter:+$irq_filter || }irq == $irq"
done
test -n "$irq_filter"
for event in irq_handler_entry irq_handler_exit; do
    echo "$irq_filter" > "$instance/events/irq/$event/filter"
    echo 1 > "$instance/events/irq/$event/enable"
done

{
    uname -a
    cat /proc/sys/kernel/random/boot_id
    printf 'minor=%s tid=%s tgid=%s duration_s=%s\n' "$minor" "$tid" "$tgid" "$seconds"
    cat "/sys/class/video4linux/video$minor/name"
    cat "/proc/$tid/stat"
    cat "$instance/trace_clock"
    printf 'irq_filter=%s\n' "$irq_filter"
    printf 'isp_stages=%s\n' "$isp_stages"
} > "$output/capture.meta"
snapshot()
{
    cat /proc/uptime > "$output/$1.uptime"
    if test -r /proc/rkisp-vir2; then cat /proc/rkisp-vir2 > "$output/$1.isp"; fi
    cat "/proc/$tgid/stat" > "$output/$1.stat"
    cat /proc/stat > "$output/$1.cpu"
    cat /proc/interrupts > "$output/$1.irq"
}
# Never activate function tracing unless the private filter is populated.
if test -w "$instance/set_ftrace_filter" && grep -qw function "$instance/available_tracers"; then
    for fn in dma_buf_attach dma_buf_detach dma_buf_map_attachment dma_buf_unmap_attachment dma_buf_release; do
        if grep -qw "^$fn" "$trace/available_filter_functions"; then echo "$fn" >> "$instance/set_ftrace_filter"; fi
    done
    if grep -q "^dma_buf_" "$instance/set_ftrace_filter"; then
        cat "$instance/set_ftrace_filter" > "$output/dma.filter"
        echo function > "$instance/current_tracer"
    fi
fi
if test -e "$instance/events/dma_fence/enable"; then echo 1 > "$instance/events/dma_fence/enable"; fi
snapshot before
if test -r /proc/mpp_service/sessions-summary; then cat /proc/mpp_service/sessions-summary > "$output/mpp.before"; fi
echo 1 > "$instance/tracing_on"
sleep "$seconds"
echo 0 > "$instance/tracing_on"
snapshot after
if test -r /proc/mpp_service/sessions-summary; then cat /proc/mpp_service/sessions-summary > "$output/mpp.after"; fi
{
    echo '# trace_clock: mono'
    cat "$instance/trace"
} > "$output/video.trace"
for cpu in "$instance"/per_cpu/cpu*; do
    echo "$cpu"
    cat "$cpu/stats"
done > "$output/stats.txt"
cat "/proc/$tid/stat" > "$output/task-after.stat"
echo "Kernel events saved to $output; private trace instance will be removed."
