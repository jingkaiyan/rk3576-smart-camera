#pragma once

namespace rkrobot
{
// Strict single-FD NV12 input and DMA-heap output. No CPU packing fallback.
bool register_preview_resize();
} // namespace rkrobot
