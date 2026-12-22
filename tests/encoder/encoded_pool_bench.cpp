// Compare local AU transport with the same timed 60-frame Annex B GOP.
#include "encoded_pool.hpp"
#include <gst/app/gstappsrc.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace rkrobot;
using namespace std::chrono_literals;

namespace
{
constexpr int count = 360;
std::array<gint64, count> started{};
std::vector<gint64> arrivals;

GstElement* launch(const std::string& text)
{
    GError* error = nullptr;
    auto* graph = gst_parse_launch(text.c_str(), &error);
    if (error || !graph)
    {
        throw std::runtime_error(error ? error->message : "graph");
    }
    return graph;
}

void receive(GstElement*, GstBuffer*, GstPad*, gpointer)
{
    arrivals.push_back(g_get_monotonic_time());
}

void release(GstElement* graph)
{
    gst_element_set_state(graph, GST_STATE_NULL);
    gst_object_unref(graph);
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    const bool publish = argc == 2 && std::string(argv[1]) == "publish";
    const bool shared = publish || (argc == 2 && std::string(argv[1]) == "pool");
    const std::string name = publish ? "k7-b1-test" : "b1-" + std::to_string(getpid());
    std::array<GstBuffer*, 60> frames{};
    uint64_t bytes = 0;
    for (unsigned i = 0; i < frames.size(); ++i)
    {
        char path[64];
        std::snprintf(path, sizeof(path), "clip/%02u.au", i);
        gchar* data = nullptr;
        gsize n{};
        if (!g_file_get_contents(path, &data, &n, nullptr))
        {
            return 2;
        }
        frames[i] = gst_buffer_new_wrapped(data, n);
        if (i)
        {
            GST_BUFFER_FLAG_SET(frames[i], GST_BUFFER_FLAG_DELTA_UNIT);
        }
        bytes += n;
    }
    const std::string caps = " caps=video/x-h265,stream-format=byte-stream,alignment=au ! ";
    const std::string app = "appsrc is-live=true format=time block=false ";
    std::unique_ptr<EncodedPool> pool;
    GstElement* tx = nullptr;
    GstElement* src = nullptr;
    if (shared)
    {
        pool = std::make_unique<EncodedPool>(name);
    }
    else
    {
        tx = launch(
            app + "name=source" + caps
            + "h265parse ! rtph265pay pt=96 mtu=1200 "
              "config-interval=-1 ! udpsink host=127.0.0.1 port=19974 sync=false async=false");
        src = gst_bin_get_by_name(GST_BIN(tx), "source");
        gst_element_set_state(tx, GST_STATE_PLAYING);
    }
    if (publish)
    {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 600; ++i)
        {
            std::this_thread::sleep_until(start + std::chrono::microseconds(i * 1000000 / 60));
            auto* au = frames[i % 60];
            GST_BUFFER_PTS(au) = i * GST_SECOND / 60;
            GST_BUFFER_DURATION(au) = GST_SECOND / 60;
            pool->publish(au, true);
        }
        for (auto* frame : frames)
        {
            gst_buffer_unref(frame);
        }
        return 0;
    }
    auto input =
        shared
            ? app + "name=shared_au max-buffers=3 max-bytes=0" + caps
            : "udpsrc address=127.0.0.1 port=19974 buffer-size=4194304 "
              "caps=application/x-rtp,media=video,encoding-name=H265,clock-rate=90000,payload=96 ! "
              "rtph265depay ! ";
    auto* rx = launch(input
                      + "h265parse ! video/x-h265,alignment=au,stream-format=byte-stream ! "
                        "fakesink name=out signal-handoffs=true sync=false async=false");
    auto* out = gst_bin_get_by_name(GST_BIN(rx), "out");
    g_signal_connect(out, "handoff", G_CALLBACK(receive), nullptr);
    gst_object_unref(out);
    gst_element_set_state(rx, GST_STATE_PLAYING);
    if (shared)
    {
        subscribe_encoded_pool(rx, name, true);
    }
    std::this_thread::sleep_for(250ms);
    const auto start = std::chrono::steady_clock::now();
    auto cpu = std::clock();
    for (int i = 0; i < count; ++i)
    {
        std::this_thread::sleep_until(start + std::chrono::microseconds(i * 1000000 / 60));
        auto* au = gst_buffer_copy(frames[i % 60]);
        GST_BUFFER_PTS(au) = i * GST_SECOND / 60;
        GST_BUFFER_DURATION(au) = GST_SECOND / 60;
        started[i] = g_get_monotonic_time();
        if (shared)
        {
            pool->publish(au, true);
            gst_buffer_unref(au);
        }
        else
        {
            gst_app_src_push_buffer(GST_APP_SRC(src), au);
        }
    }
    std::this_thread::sleep_for(150ms);
    cpu = std::clock() - cpu;
    if (src)
    {
        gst_object_unref(src);
    }
    if (tx)
    {
        release(tx);
    }
    release(rx);
    for (auto* frame : frames)
    {
        gst_buffer_unref(frame);
    }
    std::cout << (shared ? "pool" : "udp") << " bytes/s=" << bytes << " frames=" << arrivals.size()
              << " CPU_ms=" << cpu * 1000.0 / CLOCKS_PER_SEC;
    if (arrivals.size() != count)
    {
        std::cout << std::endl;
        return 1;
    }
    for (int i = 0; i < count; ++i)
    {
        arrivals[i] -= started[i];
    }
    std::sort(arrivals.begin(), arrivals.end());
    std::cout << " p50_us=" << arrivals[count / 2] << " p99_us=" << arrivals[count * 99 / 100]
              << " max_us=" << arrivals.back() << std::endl;
}
