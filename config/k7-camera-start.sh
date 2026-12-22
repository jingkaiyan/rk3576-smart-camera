#!/bin/sh
# Camera roles have no display dependency. Use a bounded, opt-in encoded pool.
set -eu
bin=/opt/rk3576/bin
sock=/run/rk3576-monitor/camera.sock
export K7_SPLIT_DISPLAY=1 RKROBOT_AU_POOL=k7-events-v1
exec "$bin/dma_session" "$sock" --prepare /usr/bin/rk3576-camera-mode rearm-readback \
    --capture "$bin/dma_capture_service" "$sock" 0 \
    --consumer "$bin/stream_service" publish --endpoint-file /data/device/publish.url \
    --bitrate 24000000 --minimum 1000000 --fps 60 --microphone \
    --consumer "$bin/monitor_service" vision /opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn
