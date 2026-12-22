#!/bin/sh
# Record only numeric telemetry, never copy detection coordinates or media.
set -eu
umask 077
out=$1
count=$2
mkdir "$out"
snap(){
 grep -E 'rkvenc|rkcifhw|rkisp_hw|\.npu|rga2' /proc/interrupts >"$out/$1.irq"
 grep -E 'ErrCnt|Output ' /proc/rkisp-vir2 >"$out/$1.isp"
 for d in /sys/bus/platform/devices/*.npu /sys/bus/platform/devices/*.rga /sys/bus/platform/devices/*.rkvenc-core /sys/bus/platform/devices/*.rkcif /sys/bus/platform/devices/rkisp-vir2;do
  test -r "$d/power/runtime_status" || continue
  printf '%s ' "$d"
  cat "$d/power/runtime_status" "$d/power/runtime_active_time" "$d/power/runtime_suspended_time" | tr '\n' ' '
  echo
 done >"$out/$1.pm"
 for p in $(pidof dma_capture_service stream_service video_ui monitor_service camera_substreams);do
  for t in /proc/"$p"/task/*;do
   test -e "$t/status" || continue
   awk -v p="$p" '/^Name:/{n=$2} /^Pid:/{id=$2} /^Cpus_allowed_list:/{print p,id,n,$2}' "$t/status" || :
  done
 done >"$out/$1.tasks"
}
snap before
for i in $(seq 1 "$count");do
 m=/run/rk3576-monitor
 printf '%s ' "$(cut -d' ' -f1 /proc/uptime)"
 cat "$m/encoder.progress"
 printf ' '
 grep -oE '"(frame|rate|age|expired|ipcGaps|inference|preprocess|time|ceiling)":"?[0-9.]+' "$m/people.json" |tr -d '"' |tr '\n' ' '
 printf 'ddr=';tr -d '\n' </sys/class/devfreq/dmc/load
 printf ' ';cat /sys/kernel/debug/rknpu/load
 sleep 1
done >"$out/windows"
snap after
