#!/bin/bash
# Installed in /run/a1/camera-test for k7-a1-sample.service only.
set -eo pipefail
cd /run/a1
exec >camera.log 2>&1
probe_env=(env GST_PLUGIN_PATH=/run/a1/compat/gstreamer-1.0 GST_REGISTRY=/run/a1/compat.reg LD_BIND_NOW=1)
bin=./compat/uhd_encoder_probe
"${probe_env[@]}" "$bin" --check | grep -Fx /run/a1/compat/gstreamer-1.0/libgstrockchipmpp.so
test ! -e a1-sample.mp4
rounds=124
detect=()
sub_at=0
if [[ -f concurrent ]]; then
    rounds=32
    detect=(--auto-detect)
    sub_at=24
elif [[ -f sub_only ]]; then
    rounds=14
    sub_at=7
fi

dmc=/sys/class/devfreq/dmc
old=$(cat "$dmc/min_freq")
cleanup(){
    trap - EXIT
    set +e
    for pid in "${sub:-}" "${ui:-}" "${probe:-}"; do
        [[ -n $pid ]] && kill -TERM "$pid" 2>/dev/null
    done
    [[ -n ${probe:-} ]] && wait "$probe"
    [[ -n ${capture:-} ]] && kill -TERM "$capture" 2>/dev/null
    wait
    echo "$old" > "$dmc/min_freq"
}
trap cleanup EXIT
trap 'exit 143' TERM
cat "$dmc/max_freq" > "$dmc/min_freq"
/usr/bin/rk3576-camera-mode prepare-monitor
/opt/rk3576/bin/display_setup /dev/dri/card0 /run/a1/eglfs.json
export QT_QPA_EGLFS_KMS_CONFIG=/run/a1/eglfs.json XDG_RUNTIME_DIR=/run/a1
export RKROBOT_DMA_SOCKET=/run/a1/camera.sock
/opt/rk3576/bin/dma_capture_service "$RKROBOT_DMA_SOCKET" 645 &
capture=$!
sleep 2
kill -0 "$capture"
"${probe_env[@]}" A1_LOCAL_MP4=1 "$bin" --camera &
probe=$!
for ((i=1; i<=rounds; i++)); do
    sleep 5
    kill -0 "$capture" "$probe" ${ui:-}
    grep -E 'ErrCnt|mainpath|BAY3D|YUVME' /proc/rkisp-vir2
    grep 'csi over' /proc/rkcif-mipi-lvds3
    grep rkvenc /proc/interrupts
    if [[ -f stop ]]; then break; fi
    if ((i == 4)); then
        /opt/rk3576/bin/video_ui --source camera --camera-profile 4k60 --auto-start "${detect[@]}" \
            --detect-cores split --detect-model /opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn \
            --no-config --report /run/a1/ui.json &
        ui=$!
    fi
    # No network listener. Use the same secondary input and scaler as camera_substreams.
    if ((sub_at && i == sub_at)); then
        [[ $(cat /sys/class/video4linux/video52/name) == rkisp_selfpath* ]]
        "${probe_env[@]}" "$bin" --substream >sub.log 2>&1 &
        sub=$!
    fi
    if ((sub_at && i == sub_at + 5)); then
        if wait "$sub"; then echo substream=passed; else echo substream=failed; fi
        unset sub
    fi
done
