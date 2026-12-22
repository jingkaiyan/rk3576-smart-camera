#!/bin/sh
# One optional local viewer. Connector bounce must not change the camera generation.
set -u
bin=/opt/rk3576/bin
hdmi=/sys/class/drm/card0-HDMI-A-1/status
child=
connected(){
    [ -S "$RKROBOT_DMA_SOCKET" ] && [ -r "$hdmi" ] && read -r link <"$hdmi" && [ "$link" = connected ]
}
stop_panel(){
    if [ -n "$child" ];then
        kill -TERM "$child" 2>/dev/null || :
        wait "$child" || :
        child=
    fi
}
trap 'stop_panel; exit 0' TERM INT
while :; do
    if ! connected;then
        stop_panel
    elif [ -z "$child" ]; then
        if "$bin/display_setup" /dev/dri/card0 "$QT_QPA_EGLFS_KMS_CONFIG"; then
            "$bin/video_ui" --source camera --camera-profile 4k60 \
                --auto-start --auto-detect --detect-cores split \
                --detect-model /opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn \
                --no-config --report /data/device/concurrent-ui-report.json &
            child=$!
            echo "event=panel_start pid=$child"
        else
            sleep 3
        fi
    elif ! kill -0 "$child" 2>/dev/null; then
        wait "$child" || :
        echo "event=panel_exit pid=$child"
        child=
        sleep 1
    fi
    sleep 1
done
