#include "shared_video_encoder.hpp"
#include "shared_video_source.hpp"
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

// One streaming thread owns each sink's timestamps and output file.
class Consumer
{
  public:
    Consumer(const char* input,
             unsigned delay_us,
             bool encoded,
             const std::string& output,
             const std::function<void(GstElement*)>& attach,
             unsigned error_after = 0,
             bool retain_first = false)
        : encoded_(encoded),
          retain_first_(retain_first),
          measure_age_(delay_us != 0)
    {
        if (!output.empty())
        {
            file_.open(output, std::ios::binary | std::ios::trunc);
            require(bool(file_), "Cannot open encoded test artifact");
        }
        const auto graph = std::string("appsrc name=") + input
                           + " ! identity name=injector sleep-time=" + std::to_string(delay_us)
                           + (error_after ? " error-after=" + std::to_string(error_after) : "")
                           + " ! fakesink name=out sync=false async=false signal-handoffs=true "
                             "enable-last-sample=false";
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph.c_str(), &error);
        const bool parsed = pipeline_ && !error;
        g_clear_error(&error);
        if (!parsed)
        {
            if (pipeline_)
            {
                gst_object_unref(pipeline_);
            }
            throw std::runtime_error("Consumer graph unavailable");
        }
        try
        {
            attach(pipeline_);
            auto* sink = gst_bin_get_by_name(GST_BIN(pipeline_), "out");
            g_signal_connect(sink, "handoff", G_CALLBACK(receive), this);
            gst_object_unref(sink);
            require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                    "Consumer failed to start");
        }
        catch (...)
        {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
            throw;
        }
    }

    ~Consumer()
    {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        gst_object_unref(pipeline_);
        if (retained_)
        {
            gst_buffer_unref(retained_);
        }
    }

    void check()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (error)
        {
            gst_message_unref(error);
            throw std::runtime_error("Consumer bus error");
        }
        require(errors_ == 0, "Consumer payload or timestamp error");
    }

    unsigned frames() const
    {
        return frames_;
    }

    double mean_age_ms() const
    {
        const auto count = age_samples_.load();
        return count ? double(age_us_.load()) / (1000.0 * count) : 0.0;
    }

    bool take_injected_error()
    {
        auto* bus = gst_element_get_bus(pipeline_);
        auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (!error)
        {
            return false;
        }
        const bool injected = std::string(GST_OBJECT_NAME(GST_MESSAGE_SRC(error))) == "injector";
        gst_message_unref(error);
        require(injected, "Unexpected error source in injected consumer");
        return true;
    }

    GstBuffer* retained_copy() const
    {
        // First handoff publishes the immutable pointer before incrementing frames_.
        require(frames_.load() > 0 && retained_, "No retained encoded frame");
        return gst_buffer_copy(retained_);
    }

  private:
    static void receive(GstElement*, GstBuffer* buffer, GstPad*, gpointer pointer) noexcept
    {
        auto& self = *static_cast<Consumer*>(pointer);
        const auto pts = GST_BUFFER_PTS(buffer);
        if (!GST_CLOCK_TIME_IS_VALID(pts)
            || (GST_CLOCK_TIME_IS_VALID(self.previous_) && pts <= self.previous_))
        {
            ++self.errors_;
        }
        self.previous_ = pts;
        if (self.measure_age_ && GST_CLOCK_TIME_IS_VALID(pts))
        {
            auto* clock = gst_element_get_clock(self.pipeline_);
            const auto now = clock ? gst_clock_get_time(clock) : GST_CLOCK_TIME_NONE;
            if (clock)
            {
                gst_object_unref(clock);
            }
            const auto base = gst_element_get_base_time(self.pipeline_);
            if (GST_CLOCK_TIME_IS_VALID(now) && now >= base && now - base >= pts)
            {
                self.age_us_ += (now - base - pts) / GST_USECOND;
                ++self.age_samples_;
            }
        }
        if (self.retain_first_ && !self.retained_)
        {
            self.retained_ = gst_buffer_ref(buffer);
        }
        if (!self.encoded_)
        {
            if (gst_buffer_n_memory(buffer) != 1
                || !gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, 0)))
            {
                ++self.errors_;
            }
        }
        else if (self.file_.is_open())
        {
            // Only compressed bytes are CPU-read, never the raw camera payload.
            GstMapInfo map{};
            if (gst_buffer_map(buffer, &map, GST_MAP_READ))
            {
                self.file_.write(reinterpret_cast<const char*>(map.data), map.size);
                gst_buffer_unmap(buffer, &map);
                if (!self.file_)
                {
                    ++self.errors_;
                }
            }
            else
            {
                ++self.errors_;
            }
        }
        ++self.frames_;
    }

    GstElement* pipeline_{};
    bool encoded_{};
    bool retain_first_{};
    bool measure_age_{};
    std::atomic<guint64> age_us_{0}, age_samples_{0};
    GstBuffer* retained_{};
    std::ofstream file_;
    GstClockTime previous_{GST_CLOCK_TIME_NONE};
    std::atomic<unsigned> frames_{0}, errors_{0};
};

unsigned capture_vmas()
{
    std::ifstream maps("/proc/self/maps");
    require(bool(maps), "Cannot read process mappings");
    unsigned count = 0;
    for (std::string line; std::getline(maps, line);)
    {
        count += line.find("/dev/video51") != std::string::npos;
    }
    return count;
}

guint64 checksum(GstBuffer* buffer)
{
    GstMapInfo map{};
    require(gst_buffer_map(buffer, &map, GST_MAP_READ), "Retained encoded packet map failed");
    guint64 value = 1469598103934665603ULL;
    for (gsize index = 0; index < map.size; ++index)
    {
        value = (value ^ map.data[index]) * 1099511628211ULL;
    }
    gst_buffer_unmap(buffer, &map);
    return value;
}

void consumer_lifecycle()
{
    auto source = std::make_shared<rkrobot::SharedVideoSource>(true, "1080p60");
    auto raw = std::make_unique<Consumer>("camera",
                                          0,
                                          false,
                                          "",
                                          [&](GstElement* p)
                                          {
                                              source->attach(p);
                                          });
    auto encoder = std::make_unique<rkrobot::SharedVideoEncoder>(source, 12000000, 60);
    auto encoded = std::make_unique<Consumer>(
        "encoded_camera",
        0,
        true,
        "",
        [&](GstElement* p)
        {
            encoder->attach(p);
        },
        0,
        true);
    const auto ready = std::chrono::steady_clock::now() + 3s;
    while (encoded->frames() < 30 && std::chrono::steady_clock::now() < ready)
    {
        source->check();
        encoder->check();
        std::this_thread::sleep_for(10ms);
    }
    require(encoded->frames() >= 30, "Lifecycle encoder did not start");
    std::unique_ptr<GstBuffer, void (*)(GstBuffer*)> retained(encoded->retained_copy(),
                                                              gst_buffer_unref);
    const auto original = checksum(retained.get());
    const auto started = std::chrono::steady_clock::now();
    const auto before = source->snapshot();
    const auto encoded_before = encoded->frames();
    for (unsigned iteration = 0; iteration < 10; ++iteration)
    {
        {
            Consumer transient("camera",
                               100000,
                               false,
                               "",
                               [&](GstElement* p)
                               {
                                   source->attach(p);
                               });
            std::this_thread::sleep_for(40ms);
        } // Cancel in-flight slow consumption, without stopping the capture owner.
        {
            Consumer faulty(
                "camera",
                0,
                false,
                "",
                [&](GstElement* p)
                {
                    source->attach(p);
                },
                5);
            bool injected = false;
            const auto deadline = std::chrono::steady_clock::now() + 1s;
            while (!injected && std::chrono::steady_clock::now() < deadline)
            {
                injected = faulty.take_injected_error();
                std::this_thread::sleep_for(5ms);
            }
            require(injected, "Consumer error injection did not occur");
        }
        {
            Consumer transient("encoded_camera",
                               0,
                               true,
                               "",
                               [&](GstElement* p)
                               {
                                   encoder->attach(p);
                               });
            std::this_thread::sleep_for(40ms);
        } // Also cancel consumers waiting for the first keyframe.
        source->check();
        encoder->check();
        raw->check();
        encoded->check();
        require(source->snapshot().subscribers == 2, "Transient raw subscription leaked");
    }
    const auto after = source->snapshot();
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    require((after.capture_frames - before.capture_frames) / elapsed >= 55.0
                && (encoded->frames() - encoded_before) / elapsed >= 55.0
                && after.capture_sequence_gaps == before.capture_sequence_gaps,
            "Healthy consumers stalled during cancellation/error handling");
    encoded.reset();
    encoder.reset();
    require(checksum(retained.get()) == original, "Retained packet changed after encoder stop");
    raw.reset();
    require(source->close(), "Lifecycle camera format restoration failed");
    require(source->snapshot().subscribers == 0, "Lifecycle subscription remained");
    source.reset();
    require(checksum(retained.get()) == original, "Retained packet changed after source close");
    retained.reset();
    require(capture_vmas() == 0, "Lifecycle capture VMA remained");
    std::cout << "lifecycle cycles=10 injected_errors=10 cancelled_raw=10 cancelled_encoded=10 "
                 "retained_packet=true closed_subscribers=0 seconds="
              << elapsed << std::endl;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string(argv[1]) == "lifecycle")
        {
            consumer_lifecycle();
            return 0;
        }
        require(argc >= 3 && argc <= 5,
                "Usage: dma_pipeline_ownership_probe raw|encode|mixed|mixed-single SECONDS "
                "[OUTPUT.h265|-] [1080p60|4k60]");
        const std::string mode = argv[1];
        const unsigned seconds = std::stoul(argv[2]);
        const std::string output = argc >= 4 && std::string(argv[3]) != "-" ? argv[3] : "";
        const std::string profile = argc == 5 ? argv[4] : "1080p60";
        const bool mixed = mode == "mixed" || mode == "mixed-single";
        require((mode == "raw" || mode == "encode" || mixed) && seconds >= 5 && seconds <= 30
                    && (mode != "raw" || output.empty())
                    && (profile == "1080p60" || profile == "4k60"),
                "Invalid workload, duration or profile");
        const auto slow_policy = mode == "mixed-single"
                                     ? rkrobot::SharedDeliveryPolicy::SinglePendingVideo
                                     : rkrobot::SharedDeliveryPolicy::LatestFrame;
        auto source = std::make_shared<rkrobot::SharedVideoSource>(true, profile);
        {
            Consumer raw("camera",
                         0,
                         false,
                         "",
                         [&](GstElement* p)
                         {
                             source->attach(p);
                         });
            std::unique_ptr<rkrobot::SharedVideoEncoder> encoder;
            std::unique_ptr<Consumer> encoded, duplicate, slow;
            if (mode != "raw")
            {
                const unsigned bitrate = profile == "4k60" ? 20000000 : 12000000;
                encoder = std::make_unique<rkrobot::SharedVideoEncoder>(source, bitrate, 60);
                encoded = std::make_unique<Consumer>("encoded_camera",
                                                     0,
                                                     true,
                                                     output,
                                                     [&](GstElement* p)
                                                     {
                                                         encoder->attach(p);
                                                     });
            }
            if (mixed)
            {
                duplicate = std::make_unique<Consumer>("encoded_camera",
                                                       0,
                                                       true,
                                                       "",
                                                       [&](GstElement* p)
                                                       {
                                                           encoder->attach(p);
                                                       });
                slow = std::make_unique<Consumer>("camera",
                                                  100000,
                                                  false,
                                                  "",
                                                  [&](GstElement* p)
                                                  {
                                                      source->attach(p, slow_policy);
                                                  });
            }
            std::this_thread::sleep_for(2s);
            const auto before = source->snapshot();
            const auto encoder_before = encoder ? encoder->progress() : rkrobot::SharedEncoderProgress{};
            const auto raw_before = raw.frames();
            const auto encoded_before = encoded ? encoded->frames() : 0;
            const auto duplicate_before = duplicate ? duplicate->frames() : 0;
            const auto slow_before = slow ? slow->frames() : 0;
            std::cout << "ready mode=" << mode << std::endl;
            const auto start = std::chrono::steady_clock::now();
            for (unsigned i = 0; i < seconds * 10; ++i)
            {
                std::this_thread::sleep_for(100ms);
                source->check();
                raw.check();
                if (encoder)
                {
                    encoder->check();
                    encoded->check();
                }
                if (slow)
                {
                    slow->check();
                    duplicate->check();
                }
            }
            const auto after = source->snapshot();
            const double elapsed =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const auto frames = after.capture_frames - before.capture_frames;
            const auto gaps = after.capture_sequence_gaps - before.capture_sequence_gaps;
            const auto raw_frames = raw.frames() - raw_before;
            const auto encoded_frames = encoded ? encoded->frames() - encoded_before : 0;
            const auto duplicate_frames = duplicate ? duplicate->frames() - duplicate_before : 0;
            const auto slow_frames = slow ? slow->frames() - slow_before : 0;
            const auto encoder_after = encoder ? encoder->progress() : rkrobot::SharedEncoderProgress{};
            const auto mean_age_ms = [](auto earlier, auto later)
            {
                const auto frames = later.timed_frames - earlier.timed_frames;
                return frames ? double(later.total_age_us - earlier.total_age_us)
                                    / (frames * 1000.0) : 0.0;
            };
            std::cout << "{\"mode\":\"" << mode << "\",\"seconds\":" << elapsed
                      << ",\"capture_frames\":" << frames << ",\"sequence_gaps\":" << gaps
                      << ",\"pool\":" << after.capture_pool_size
                      << ",\"leased_peak\":" << after.capture_leased_peak
                      << ",\"capture_vmas\":" << capture_vmas() << ",\"raw_frames\":" << raw_frames
                      << ",\"encoded_frames\":" << encoded_frames
                      << ",\"duplicate_frames\":" << duplicate_frames
                      << ",\"encoder_input_frames\":" << encoder_after.input.frames - encoder_before.input.frames
                      << ",\"encoder_output_frames\":" << encoder_after.output.frames - encoder_before.output.frames
                      << ",\"encoder_input_age_ms\":" << mean_age_ms(encoder_before.input, encoder_after.input)
                      << ",\"encoder_output_age_ms\":" << mean_age_ms(encoder_before.output, encoder_after.output)
                      << ",\"slow_frames\":" << slow_frames
                      << ",\"slow_mean_age_ms\":" << (slow ? slow->mean_age_ms() : 0)
                      << ",\"delivery_errors\":" << after.delivery_errors << "}" << std::endl;
            require(frames / elapsed >= 55.0 && gaps == 0 && capture_vmas() == 0,
                    "Capture throughput, sequence or mapping regression");
            require(raw_frames / elapsed >= 55.0 && after.delivery_errors == before.delivery_errors,
                    "Fast raw consumer or delivery regression");
            require(!encoded || encoded_frames / elapsed >= 55.0,
                    "Encoder did not sustain the workload");
            require(!duplicate || duplicate_frames / elapsed >= 55.0,
                    "Second encoded consumer did not sustain the workload");
        }
        require(source->close(), "Camera format restoration failed");
        require(capture_vmas() == 0, "Capture VMA remained after close");
        require(source->snapshot().subscribers == 0, "Consumer subscription remained after close");
        std::cout << "closed subscribers=0" << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
