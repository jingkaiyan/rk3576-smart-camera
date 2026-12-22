# Upstream LGPL sources have their own warning/format policy.
find_library(qtgl_gstgl NAMES gstgl-1.0 REQUIRED)
find_library(qtgl_gstvideo NAMES gstvideo-1.0 REQUIRED)
find_library(qtgl_x11extras NAMES Qt5X11Extras REQUIRED)
find_path(qtgl_config_dir gst/gl/gstglconfig.h
    PATHS /usr/lib/aarch64-linux-gnu/gstreamer-1.0/include
          /usr/lib/x86_64-linux-gnu/gstreamer-1.0/include REQUIRED)
set(qtgl_moc_files "")
foreach(header qtitem qtwindow qtglrenderer)
    set(output "${CMAKE_CURRENT_BINARY_DIR}/moc_${header}.cpp")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${RKROBOT_QT5_MOC}" "-I${RKROBOT_QT5_INCLUDE_DIR}"
                "-I${RKROBOT_QT5_INCLUDE_DIR}/QtCore" -o "${output}"
                "${CMAKE_CURRENT_SOURCE_DIR}/${header}.h"
        DEPENDS "${header}.h" VERBATIM)
    list(APPEND qtgl_moc_files "${output}")
endforeach()
add_library(rkrobot_qmlgl MODULE gstplugin.cc gstqtelement.cc gstqsgmaterial.cc
    gstqtglutility.cc gstqtoverlay.cc gstqtsink.cc gstqtsrc.cc qtglrenderer.cc
    qtitem.cc qtwindow.cc ${qtgl_moc_files})
target_compile_features(rkrobot_qmlgl PRIVATE cxx_std_11)
target_include_directories(rkrobot_qmlgl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    ${qt_include_dirs} "${RKROBOT_QT5_INCLUDE_DIR}/QtX11Extras" ${qtgl_config_dir})
target_link_libraries(rkrobot_qmlgl PRIVATE ${qt_libraries} ${qtgl_gstgl}
    ${qtgl_gstvideo} ${qtgl_x11extras} PkgConfig::GST)
if(CMAKE_CROSSCOMPILING)
    target_link_libraries(rkrobot_qmlgl PRIVATE "${RKROBOT_QT_CXX_RUNTIME}")
endif()
target_compile_definitions(rkrobot_qmlgl PRIVATE HAVE_QT_X11 HAVE_QT_EGLFS
    GST_USE_UNSTABLE_API PACKAGE="rk3576-gst-qt5" PACKAGE_VERSION="1.24.2"
    GST_LICENSE="LGPL" GST_PACKAGE_NAME="RK3576\ Qt5\ EGL\ bridge"
    GST_PACKAGE_ORIGIN="https://gstreamer.freedesktop.org/")
set_target_properties(rkrobot_qmlgl PROPERTIES OUTPUT_NAME gstqmlgl
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qt-plugin")
