#!/bin/bash
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
unset LD_LIBRARY_PATH PERF_EXEC_PATH
id
for c in perf addr2line objdump rkcam-memstat rkcam-trace resource_status tailscale rkmon media-ctl v4l2-ctl;do
  test "$(command -v "$c")" = "/usr/bin/$c"
  test -x "/usr/bin/$c"
  command -v "$c"
done
d=$(mktemp -d /tmp/k7-diag.XXXXXX)
trap 'rm -f "$d"/{sample,report,trace,features,counters}; rmdir "$d"' EXIT
perf --version
perf version --build-options >"$d/features"
for feature in dwarf libbfd libelf libunwind libdw-dwarf-unwind bpf zstd; do
 grep -E " +$feature: +\\[ on" "$d/features"
done
addr2line --version|sed -n '1p'
objdump -f /opt/rk3576/tools/perf/bin/perf |grep aarch64
rkmon -version
media-ctl -p -d /dev/media0 >/dev/null
v4l2-ctl --version
tailscale version |sed -n '1p'
rkcam-memstat --help
printf 'RKTRACE1 1 0 0 0\n100 1 1 0 0 1 0 0 1\n' >"$d/trace"
rkcam-trace --replay "$d/trace" |grep -o '"seen":1'
resource_status 1|grep -o '"valid":true'
# ARMv8 CPU_CYCLES (0x11) and INST_RETIRED (0x08) belong to distinct cluster PMUs.
for cpu in 0 4; do
    case "$cpu" in 0) pmu=armv8_cortex_a53;; 4) pmu=armv8_cortex_a72;; esac
    taskset -c "$cpu" perf stat -x, -o "$d/counters" \
        -e "task-clock,$pmu/event=0x11/u,$pmu/event=0x08/u" \
        -- sha256sum /opt/rk3576/tools/perf/bin/perf >/dev/null
    cat "$d/counters"
    awk -F, '/event=0x11|event=0x08/ {if ($1+0>0) n++} END {exit n!=2}' "$d/counters"
done
perf record -o "$d/sample" -e cpu-clock:u -F 99 --call-graph dwarf,8192 -- sh -c 'for i in 1 2 3 4;do sha256sum /opt/rk3576/tools/perf/bin/perf >/dev/null;done'
perf report -i "$d/sample" --stdio --percent-limit 1 >"$d/report"
grep -Eq '^# Samples: [1-9]' "$d/report"
grep -E '^# Samples:|^# Event count|sha256sum|busybox' "$d/report" |sed -n '1,6p'
test -z "${LD_LIBRARY_PATH:-}"
echo K7_TOOLS_PASS
