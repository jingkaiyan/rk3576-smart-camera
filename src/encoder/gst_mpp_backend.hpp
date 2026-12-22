#pragma once
#include <string>

namespace rkrobot
{
// Call after gst_init and before constructing any MPP encoder/decoder.
// K7 builds require the project colour-signalling backend; host builds are a no-op.
// No environment mutation, system installation, camera or audio access.
void ensure_mpp_color_backend();
std::string mpp_color_backend_path();
} // namespace rkrobot
