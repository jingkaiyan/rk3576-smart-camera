#!/bin/bash
# Rebuild UI and services together. Only the approved RKNN model is reused.
set -euo pipefail
mkdir -p build/fhd/current
cmake --build build/bsp-display-app --target monitor_service stream_service dma_capture_service camera_substreams video_ui -j4 >build/fhd/current/build.log 2>&1 || { tail -n 14 build/fhd/current/build.log;exit 1; }
for n in monitor_service stream_service dma_capture_service camera_substreams video_ui;do cp build/bsp-display-app/$n build/fhd/current/$n;build/bsp-sdk/rootfs-display-out/host/bin/patchelf --force-rpath --set-rpath /opt/k7-media/lib:/opt/rk3576/lib build/fhd/current/$n;done

cp build/ai17/release/model.rknn build/fhd/current/
cmp build/ai17/release/model.rknn build/zcopy/release/model.rknn

