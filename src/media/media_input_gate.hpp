#pragma once
#include <memory>
#include <mutex>
typedef struct _GstElement GstElement;

namespace rkrobot
{
struct MediaInputGate
{
    std::mutex mutex;
    bool sealed{false};
    bool awaiting_video_keyframe{false}; // Protected by mutex; each mux starts at a decodable AU.
};

// Obtain during owner-thread attachment. Each pipeline has its own gate.
std::shared_ptr<MediaInputGate> media_input_gate(GstElement* pipeline);
// Wait for current nonblocking appsrc submissions, then reject future ones.
// Does not stop or seal any shared producer or another consumer's pipeline.
void seal_media_inputs(GstElement* pipeline);
} // namespace rkrobot
