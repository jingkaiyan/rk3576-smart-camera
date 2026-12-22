#include "gst_mpp_backend.hpp"
#include <gst/gst.h>
#include <filesystem>
#include <mutex>
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::once_flag backend_once;
std::string loaded_path;

#if RKROBOT_PROJECT_MPP_COLOR
bool color_marker()
{
    const auto type = g_type_from_name("GstMppEnc");
    if (!type)
    {
        return false;
    }
    auto* klass = static_cast<GObjectClass*>(g_type_class_ref(type));
    const auto* property = g_object_class_find_property(klass, "colorimetry-signalling-version");
    const auto* stride = g_object_class_find_property(klass, "allow-unaligned-vstride");
    const bool supported = property && G_IS_PARAM_SPEC_UINT(property)
                           && G_PARAM_SPEC_UINT(property)->default_value >= 2
                           && stride && G_IS_PARAM_SPEC_BOOLEAN(stride);
    g_type_class_unref(klass);
    return supported;
}

std::filesystem::path project_plugin()
{
    const auto directory = std::filesystem::canonical("/proc/self/exe").parent_path();
    for (const auto& path : {directory / "gstreamer-1.0/libgstrockchipmpp.so",
                             directory.parent_path() / "lib/gstreamer-1.0/libgstrockchipmpp.so"})
    {
        if (std::filesystem::is_regular_file(path))
        {
            return std::filesystem::canonical(path);
        }
    }
    throw std::runtime_error("Project MPP colour backend missing beside executable; deploy "
                             "matching gstreamer-1.0 directory");
}

void load_backend()
{
    if (!gst_is_initialized())
    {
        throw std::runtime_error("GStreamer must be initialized before MPP backend selection");
    }
    const auto path = project_plugin();
    if (g_type_from_name("GstMppEnc") && !color_marker())
    {
        throw std::runtime_error("Unpatched MPP type already loaded; restart with project backend "
                                 "before constructing media elements");
    }
    GError* error = nullptr;
    auto* plugin = gst_plugin_load_file(path.c_str(), &error);
    if (!plugin)
    {
        const std::string message = error ? error->message : "Unknown loader failure";
        g_clear_error(&error);
        throw std::runtime_error("Cannot load project MPP colour backend: " + message);
    }
    const char* filename = gst_plugin_get_filename(plugin);
    loaded_path = filename ? filename : "";
    gst_object_unref(plugin);
    if (!color_marker() || loaded_path.empty()
        || std::filesystem::canonical(loaded_path) != path)
    {
        throw std::runtime_error(
            "MPP colour backend implementation/path verification failed");
    }
}
#else
void load_backend()
{
    loaded_path = "host-no-hardware-backend-required";
}
#endif
} // namespace

void ensure_mpp_color_backend()
{
    std::call_once(backend_once, load_backend);
}

std::string mpp_color_backend_path()
{
    ensure_mpp_color_backend();
    return loaded_path;
}
} // namespace rkrobot
