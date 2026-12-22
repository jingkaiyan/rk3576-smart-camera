#!/bin/sh
# Run locally on K7. Never capture media. Verify process continuity. Use check_ddr_window.py on stdout.
set -eu
sample(){
    echo "boot=$(cat /proc/sys/kernel/random/boot_id)"
    echo "roles=$(ids | tr '\n' ',')"
    cat /proc/uptime
    grep -E 'frame amount|csi over flow|frame dma end|not active buf|csi bandwidth lack|csi size err' /proc/rkcif-mipi-lvds3
    grep -E 'Isp offline mode|Isp online|Interrupt |Output |BAY3D |YUVME ' /proc/rkisp-vir2
    cat /sys/class/devfreq/dmc/load
    grep -oE '"(frame|ipcGaps|age|directDma|ready|rate)":[0-9a-z.]+' /run/rk3576-monitor/people.json
    journalctl -u rk3576-camera-monitor -b -n 24 -o short-monotonic | grep stream_status | tail -n 1
    journalctl -u aux720 -b -n 3 -o short-monotonic | grep 'profile=720' | tail -n 1
}
ids() { for name in dma_capture_service stream_service monitor_service video_ui probe; do pidof "$name" || exit 1; done; }
# ErrCnt alone misses PIC_SIZE_ERROR. Use journald cursor, not wall time.
cursor=$(journalctl -k -b -n 1 --show-cursor | sed -n 's/^-- cursor: //p')
test -n "$cursor"
ids0=$(ids)
sample
sleep "${1:-120}"
sample
test "$ids0" = "$(ids)"
events=$(journalctl -k -b --after-cursor="$cursor" -o cat)
printf '%s\n' "$events" | awk '
    /CIF_ISP_PIC_SIZE_ERROR/ { size++ }
    /MIPI drop frame/ { drop++ }
    /csi fifo overflow/ { fifo++ }
    END { printf "kernel_size=%d kernel_drop=%d kernel_fifo=%d\n",size,drop,fifo }'
echo window_complete
