#pragma once
#include <string>

namespace rkrobot
{
// JPEG YCbCr uses full-range samples, unlike common limited-range video inputs.
std::string jpeg_input_caps();
} // namespace rkrobot
