# RK3576 Qt5 EGL compatibility

Upstream: GStreamer 1.24.2, `subprojects/gst-plugins-good/ext/qt`.
Original source hashes are in UPSTREAM.json; upstream LGPL license is in COPYING.
`rk3576-egl-gles.patch` contains the two source changes:

1. `gstqtglutility.cc`: on X11, detect an actual current EGL context before
   falling back to GLX. Stock 1.24.2 prioritizes GLX at compile time, which fails
   with the K7 Qt xcb_egl / Mali OpenGL ES context.
2. `gstqsgmaterial.cc`: declare GLSL ES fragment float/int precision before the
   varying/uniform declarations. The tested Mali driver rejects the upstream
   fragment shader without a default precision declaration.

The CMake build is project-local. It does not replace the system GStreamer
plugin or GPU libraries. The launcher selects build/qt-ui-k7/qt-plugin first.
Upstream source layout and formatting are retained; project C++ code follows
the root .clang-format. This is a compatibility fix, not a zero-copy claim.

References:
- https://github.com/GStreamer/gstreamer/tree/1.24.2/subprojects/gst-plugins-good/ext/qt
- https://gstreamer.freedesktop.org/documentation/qmlgl/qmlglsink.html
