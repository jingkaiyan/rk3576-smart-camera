#!/bin/bash
set -eu
cd "$1"
gcc -shared -fPIC -Wl,-z,defs -O2 -include gstsrt-122/compat.h \
 '-DPACKAGE="rk3576-gstsrt"' '-DVERSION="1.22.12"' '-DGST_LICENSE="LGPL"' \
 '-DGST_PACKAGE_NAME="RK3576"' '-DGST_PACKAGE_ORIGIN="local"' \
 gstsrt-122/*.c $(pkg-config --cflags --libs gstreamer-base-1.0 gio-2.0) \
 -Isrs-6.0-r4/trunk/objs/srt/include -L srt-shared -lsrt \
 -Wl,-rpath,"$PWD/srt-shared" -o plugins/libgstsrt.so.new
mv plugins/libgstsrt.so.new plugins/libgstsrt.so
GST_PLUGIN_PATH=$PWD/plugins LD_PRELOAD=$PWD/srt-shared/libsrt.so gst-inspect-1.0 srt
