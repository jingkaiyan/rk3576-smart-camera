set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# Keep the ASCII path used to build the SDK's host tools and pkg-config files.
set(RKROBOT_BSP_OUTPUT "/srv/rk3576/build/bsp-sdk/rootfs-media-out"
    CACHE PATH "Matching K7 multimedia Buildroot output")
include("${RKROBOT_BSP_OUTPUT}/host/share/buildroot/toolchainfile.cmake")

set(PKG_CONFIG_EXECUTABLE "${RKROBOT_BSP_OUTPUT}/host/bin/pkgconf"
    CACHE FILEPATH "Target pkg-config wrapper")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CMAKE_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR}
    "${CMAKE_SYSROOT}/usr/lib/pkgconfig:${CMAKE_SYSROOT}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")
