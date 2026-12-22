#pragma once

namespace rkrobot
{
// Call after gst_init(), before parsing a graph containing rkspeechdenoise.
void register_speech_filter();
} // namespace rkrobot
