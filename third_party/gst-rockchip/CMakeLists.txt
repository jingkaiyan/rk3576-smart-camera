cmake_minimum_required(VERSION 3.16)
project(rkrobot_gst_rockchip LANGUAGES C)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MPPGST REQUIRED IMPORTED_TARGET
    gstreamer-base-1.0>=1.18 gstreamer-video-1.0 gstreamer-allocators-1.0
    gstreamer-pbutils-1.0 rockchip_mpp librga)
include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_INCLUDES ${MPPGST_INCLUDE_DIRS})
foreach(format NV12_10LE40 NV16_10LE40)
    check_c_source_compiles("#include <gst/video/video-format.h>\nint main(void) { return GST_VIDEO_FORMAT_${format}; }" HAVE_${format})
endforeach()
configure_file(config.h.in config.h)
set(mpp_dir "${CMAKE_CURRENT_SOURCE_DIR}/gst/rockchipmpp")
set(mpp_sources gstmpp.c gstmppallocator.c gstmppdec.c
    gstmppjpegdec.c gstmppvideodec.c gstmppenc.c
    gstmppjpegenc.c gstmpph264enc.c gstmpph265enc.c gstmppvp8enc.c
    gstmppalphadecodebin.c gstmppvpxalphadecodebin.c)
list(TRANSFORM mpp_sources PREPEND "${mpp_dir}/")
add_library(rkrobot_gst_rockchip SHARED ${mpp_sources})
target_include_directories(rkrobot_gst_rockchip PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(rkrobot_gst_rockchip PRIVATE HAVE_CONFIG_H
    G_DISABLE_CAST_CHECKS G_DISABLE_ASSERT G_DISABLE_DEPRECATED
    UNUSED=__attribute__\(\(unused\)\))
target_compile_options(rkrobot_gst_rockchip PRIVATE -Wall -Wextra -fno-strict-aliasing -fvisibility=hidden)
target_link_libraries(rkrobot_gst_rockchip PRIVATE PkgConfig::MPPGST)
set_target_properties(rkrobot_gst_rockchip PROPERTIES OUTPUT_NAME gstrockchipmpp
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/gstreamer-1.0")
install(TARGETS rkrobot_gst_rockchip LIBRARY DESTINATION lib/gstreamer-1.0)
