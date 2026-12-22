#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
qt_runtime="$project_dir/build/qt-runtime/usr"
export LD_LIBRARY_PATH="$qt_runtime/lib/aarch64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export GST_PLUGIN_PATH_1_0="$project_dir/build/qt-ui-k7/qt-plugin:$qt_runtime/lib/aarch64-linux-gnu/gstreamer-1.0${GST_PLUGIN_PATH_1_0:+:$GST_PLUGIN_PATH_1_0}"
export QML2_IMPORT_PATH="$qt_runtime/lib/aarch64-linux-gnu/qt5/qml${QML2_IMPORT_PATH:+:$QML2_IMPORT_PATH}"
export GST_REGISTRY_1_0="${GST_REGISTRY_1_0:-$project_dir/build/qt-ui-k7/gst-registry.bin}"
export QT_XCB_GL_INTEGRATION=xcb_egl
export GST_GL_PLATFORM=egl
export GST_GL_API=gles2
export DISPLAY="${DISPLAY:-:0}"
export XAUTHORITY="${XAUTHORITY:-$HOME/.Xauthority}"
# Keep the UI-instance and shared release leases until its child has exited.
exec flock -F -n "$project_dir/build/qt-ui-k7/preview-ui.lock" \
    python3 "$project_dir/tools/app_release.py" launch --project "$project_dir" -- \
    "$project_dir/build/qt-ui-k7/video_ui" "$@"
