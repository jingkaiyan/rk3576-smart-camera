// Replay one pre-encoded one-second closed GOP, without opening camera or audio devices.
#include "encoded_pool.hpp"
#include "event_recording.hpp"
#include <QJsonDocument>
#include <gst/gst.h>
#include <array>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <unistd.h>

using namespace rkrobot;
using namespace std::chrono_literals;

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    if (argc != 4)
    {
        return 2;
    }
    EventRecordingPolicy policy;
    policy.hevc = std::string(argv[2]) == "hevc";
    const bool slow = std::string(argv[3]) == "slow";
    if (slow)
    {
        policy.queue_bytes = policy.ring_bytes;
    }
    std::array<GstBuffer*, 60> frames{};
    for (unsigned i = 0; i < frames.size(); ++i)
    {
        char path[48];
        std::snprintf(path, sizeof(path), "clip/%02u.au", i);
        gchar* data = nullptr;
        gsize size{};
        if (!g_file_get_contents(path, &data, &size, nullptr))
        {
            return 2;
        }
        frames[i] = gst_buffer_new_wrapped(data, size);
        GST_BUFFER_DURATION(frames[i]) = GST_SECOND / 60;
        if (i)
        {
            GST_BUFFER_FLAG_SET(frames[i], GST_BUFFER_FLAG_DELTA_UNIT);
        }
    }
    EventRecorder recorder(argv[1],
                           policy,
                           [slow](const char* stage)
                           {
                               if (slow && std::string(stage) == "write")
                               {
                                   std::this_thread::sleep_for(100ms);
                               }
                           });
    const auto name = "b2-" + std::to_string(getpid());
    EncodedPool pool(name);
    EncodedReader playback(name, policy.hevc);
    std::atomic<bool> stop{false};
    const int count = slow ? 960 : 1560;
    int received = 0;
    bool valid = true;
    std::thread consumer(
        [&]
        {
            while (!stop)
            {
                auto* sample = playback.next(30);
                if (!sample)
                {
                    continue;
                }
                if (GST_BUFFER_PTS(sample) != GstClockTime(received) * GST_SECOND / 60)
                {
                    valid = false;
                }
                ++received;
                gst_buffer_unref(sample);
            }
        });
    const auto start = std::chrono::steady_clock::now();
    gint64 max_us = 0;
    for (int i = 0; i < count; ++i)
    {
        std::this_thread::sleep_until(start + std::chrono::nanoseconds(i * GST_SECOND / 60));
        auto* au = frames[i % 60];
        GST_BUFFER_PTS(au) = GST_BUFFER_DTS(au) = i * GST_SECOND / 60;
        const auto before = g_get_monotonic_time();
        recorder.push(au, 100 * GST_SECOND);
        max_us = std::max(max_us, g_get_monotonic_time() - before);
        pool.publish(au, policy.hevc);
        if (i == 480)
        {
            recorder.trigger("first", "person", 108 * GST_SECOND);
        }
        if (i == 600)
        {
            recorder.trigger("second", "motion", 110 * GST_SECOND);
        }
        if (i == 660)
        {
            recorder.trigger("first", "person", 108 * GST_SECOND);
        }
    }
    std::this_thread::sleep_for(100ms);
    stop = true;
    consumer.join();
    for (auto* frame : frames)
    {
        gst_buffer_unref(frame);
    }
    for (int i = 0; i < 200; ++i)
    {
        auto state = recorder.snapshot();
        if (state["phase"] == "Error" || state["completed"].toInt())
        {
            break;
        }
        std::this_thread::sleep_for(25ms);
    }
    auto state = recorder.snapshot();
    state["live_frames"] = received;
    state["ordered"] = valid;
    state["max_push_us"] = qint64(max_us);
    std::cout << QJsonDocument(state).toJson(QJsonDocument::Compact).constData() << std::endl;
    const bool saved = state["completed"].toInt() == 1 && state["merged"].toInt() == 1
                       && state["duplicates"].toInt() == 1 && state["accepted"].toInt() == 2;
    const bool isolated =
        state["completed"].toInt() == 0 && state["error"] == "event_writer_backpressure";
    return received == count && valid && (slow ? isolated : saved) ? 0 : 1;
}
