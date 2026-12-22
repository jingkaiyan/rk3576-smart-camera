#include "shared_video_encoder.hpp"
#include "shared_video_source.hpp"
#include "media_input_gate.hpp"
#include "gst_encoded_consumer_limit.hpp"
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;

void require(bool condition, const char* reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}

class Consumer {
public:
    std::atomic<unsigned> frames{0};

    Consumer(rkrobot::SharedVideoEncoder& encoder, bool slow)
    {
        const std::string graph = "appsrc name=encoded_camera ! identity sleep-time="
            + std::to_string(slow ? 150000 : 0)
            + " ! fakesink name=out sync=false async=false signal-handoffs=true enable-last-sample=false";
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph.c_str(), &error);
        const bool valid = pipeline_ && !error;
        g_clear_error(&error);
        require(valid, "consumer graph unavailable");
        encoder.attach(pipeline_);
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "out");
        g_signal_connect(sink, "handoff", G_CALLBACK(receive), this);
        gst_object_unref(sink);
        require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "consumer start failed");
    }

    ~Consumer()
    {
        rkrobot::seal_media_inputs(pipeline_);
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
    }

    bool overflow()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (!error)
            return false;
        const bool bounded = rkrobot::is_encoded_consumer_limit(error);
        gst_message_unref(error);
        require(bounded, "consumer failed for a reason other than queue limit");
        return true;
    }

private:
    GstElement* pipeline_{};
    static void receive(GstElement*, GstBuffer*, GstPad*, gpointer data)
    {
        ++static_cast<Consumer*>(data)->frames;
    }
};

void tick(rkrobot::SharedVideoSource& source, rkrobot::SharedVideoEncoder& encoder)
{
    source.check();
    encoder.check();
    std::this_thread::sleep_for(5ms);
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(&argc, &argv);
    try {
        const std::string profile = argc > 1 ? argv[1] : "1080p60";
        auto source = std::make_shared<rkrobot::SharedVideoSource>(true, profile);
        rkrobot::SharedVideoEncoder encoder(source, 12000000, 30);
        Consumer healthy(encoder, false);
        const auto warmup = std::chrono::steady_clock::now() + 6s;
        while (std::chrono::steady_clock::now() < warmup)
            tick(*source, encoder);
        const auto before = source->snapshot();
        const auto received_before = healthy.frames.load();
        for (unsigned cycle = 0; cycle < 3; ++cycle) {
            const auto received = healthy.frames.load();
            {
                Consumer slow(encoder, true);
                const auto deadline = std::chrono::steady_clock::now() + 5s;
                while (!slow.overflow()) {
                    require(std::chrono::steady_clock::now() < deadline, "slow consumer did not reach bounded limit");
                    tick(*source, encoder);
                }
                require(healthy.frames > received, "slow consumer stalled healthy consumer");
            }
            const auto recover = std::chrono::steady_clock::now() + 1s;
            while (std::chrono::steady_clock::now() < recover)
                tick(*source, encoder);
            std::cout << "cycle=" << cycle + 1 << " isolated_overflow=1 healthy_frames=" << healthy.frames << '\n';
        }
        Consumer reconnected(encoder, false);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (reconnected.frames < 60) {
            require(std::chrono::steady_clock::now() < deadline, "fresh consumer failed to recover");
            tick(*source, encoder);
        }
        const auto after = source->snapshot();
        const auto captured = after.capture_frames - before.capture_frames;
        const auto delivered = healthy.frames.load() - received_before;
        require(after.capture_sequence_gaps == before.capture_sequence_gaps, "capture gaps during consumer fault");
        require(captured > 100 && delivered * 10 >= captured * 9, "healthy encoding fell behind capture");
        std::cout << "PASS captured=" << captured << " healthy=" << delivered
                  << " capture_gaps=" << after.capture_sequence_gaps - before.capture_sequence_gaps
                  << " leased_peak=" << after.capture_leased_peak
                  << " pool=" << after.capture_pool_size << " reconnected=" << reconnected.frames << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
