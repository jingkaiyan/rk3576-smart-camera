#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <arpa/inet.h>

namespace
{
using Clock = std::chrono::steady_clock;
constexpr unsigned fps = 30;
constexpr unsigned marker_bits = 32; // Sequence and its 16-bit complement.
constexpr unsigned cell = 16;
constexpr unsigned origin = 16;

class Pipeline
{
  public:
    explicit Pipeline(const std::string& graph)
    {
        GError* error = nullptr;
        pipeline_ = gst_parse_launch(graph.c_str(), &error);
        if (error || !pipeline_)
        {
            if (error)
            {
                g_error_free(error);
            }
            if (pipeline_)
            {
                gst_object_unref(pipeline_);
            }
            throw std::runtime_error("probe graph/plugin unavailable");
        }
        bus_ = gst_element_get_bus(pipeline_);
    }

    ~Pipeline()
    {
        stop();
        gst_object_unref(bus_);
        gst_object_unref(pipeline_);
    }

    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;

    GstElement* get() const
    {
        return pipeline_;
    }

    void start()
    {
        if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("probe PLAYING failed");
        }
    }

    void check()
    {
        auto* message = gst_bus_pop_filtered(bus_, GST_MESSAGE_ERROR);
        if (!message)
        {
            return;
        }
        GError* error = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(message, &error, &debug);
        std::cerr << "synthetic probe: " << (error ? error->message : "unknown error") << '\n';
        if (error)
        {
            g_error_free(error);
        }
        g_free(debug);
        gst_message_unref(message);
        throw std::runtime_error("probe bus error");
    }

    unsigned stop()
    {
        if (stopped_)
        {
            return 0;
        }
        const auto began = Clock::now();
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        stopped_ = true;
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();
    }

  private:
    GstElement* pipeline_{};
    GstBus* bus_{};
    bool stopped_{};
};

struct SourceState
{
    GstVideoInfo info{};
    std::atomic<unsigned> sequence{0};
    std::atomic<unsigned> failures{0};

    static GstPadProbeReturn stamp(GstPad*, GstPadProbeInfo* info, gpointer context) noexcept
    {
        auto& self = *static_cast<SourceState*>(context);
        auto* buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
        GST_PAD_PROBE_INFO_DATA(info) = buffer;
        GstVideoFrame frame{};
        if (!buffer || !gst_video_frame_map(&frame, &self.info, buffer, GST_MAP_WRITE))
        {
            ++self.failures;
            return GST_PAD_PROBE_DROP;
        }
        const unsigned sequence = self.sequence.load() + 1;
        const std::uint32_t code = (sequence & 0xffff) | ((~sequence & 0xffff) << 16);
        auto* luma = static_cast<guint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
        const auto stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        for (unsigned bit = 0; bit < marker_bits; ++bit)
        {
            for (unsigned row = 0; row < cell; ++row)
            {
                std::memset(luma + (origin + row) * stride + origin + bit * cell,
                            (code >> bit) & 1 ? 224 : 32,
                            cell);
            }
        }
        gst_video_frame_unmap(&frame);
        self.sequence = sequence;
        return GST_PAD_PROBE_OK;
    }
};

unsigned read_marker(GstSample* sample)
{
    GstVideoInfo info{};
    GstVideoFrame frame{};
    if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample))
        || GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_NV12
        || GST_VIDEO_INFO_WIDTH(&info) < static_cast<int>(origin + marker_bits * cell)
        || GST_VIDEO_INFO_HEIGHT(&info) < static_cast<int>(origin + cell)
        || !gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ))
    {
        return 0;
    }
    const auto* luma = static_cast<const guint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
    const auto stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
    std::uint32_t code = 0;
    bool ambiguous = false;
    for (unsigned bit = 0; bit < marker_bits; ++bit)
    {
        unsigned sum = 0;
        for (unsigned y = 4; y < 12; ++y)
        {
            for (unsigned x = 4; x < 12; ++x)
            {
                sum += luma[(origin + y) * stride + origin + bit * cell + x];
            }
        }
        const auto average = sum / 64;
        ambiguous = ambiguous || (average > 80 && average < 176);
        if (average >= 128)
        {
            code |= std::uint32_t{1} << bit;
        }
    }
    gst_video_frame_unmap(&frame);
    const auto sequence = code & 0xffff;
    return !ambiguous && sequence && ((code >> 16) == (~sequence & 0xffff)) ? sequence : 0;
}

struct Reception
{
    unsigned generation{}, join_source{}, first{}, last{}, frames{}, max_lag{}, marker_errors{};
    unsigned first_frame_ms{}, stop_ms{};
    bool lag_measured{false};
};

Reception receive(Pipeline* producer,
                  SourceState* source,
                  bool hardware,
                  const std::string& host,
                  unsigned port,
                  unsigned generation,
                  unsigned minimum_source = 0)
{
    Reception result;
    result.generation = generation;
    result.join_source = source ? source->sequence.load() : minimum_source;
    result.lag_measured = source != nullptr;
    const auto graph =
        "srtsrc uri=srt://" + host + ":" + std::to_string(port)
        + "?mode=caller latency=80 poll-timeout=100 ! tsdemux name=demux "
        + "demux. ! queue max-size-buffers=8 max-size-bytes=1048576 max-size-time=500000000 ! "
        + "h265parse ! video/x-h265,stream-format=byte-stream,alignment=au ! "
        + (hardware ? "mppvideodec format=NV12 ignore-error=false max-errors=1"
                    : "avdec_h265 ! videoconvert")
        + " ! video/x-raw,format=NV12 ! appsink name=decoded sync=false "
          "max-buffers=4 drop=true wait-on-eos=false enable-last-sample=false";
    Pipeline receiver(graph);
    auto* element = gst_bin_get_by_name(GST_BIN(receiver.get()), "decoded");
    std::unique_ptr<GstElement, decltype(&gst_object_unref)> sink(element, gst_object_unref);
    const auto began = Clock::now();
    receiver.start();
    while (result.frames < 20 && Clock::now() - began < std::chrono::seconds(5))
    {
        if (producer)
        {
            producer->check();
        }
        receiver.check();
        std::unique_ptr<GstSample, decltype(&gst_sample_unref)> sample(
            gst_app_sink_try_pull_sample(GST_APP_SINK(sink.get()), 100 * GST_MSECOND),
            gst_sample_unref);
        if (!sample)
        {
            continue;
        }
        const auto sequence = read_marker(sample.get());
        if (!sequence)
        {
            ++result.marker_errors;
            continue;
        }
        const auto current = source ? source->sequence.load() : sequence;
        if (sequence < result.join_source || sequence <= result.last || sequence > current)
        {
            throw std::runtime_error("stale/non-monotonic decoded source marker");
        }
        const auto lag = current - sequence;
        if (lag > fps)
        {
            throw std::runtime_error("decoded source marker older than one second");
        }
        if (!result.first)
        {
            result.first = sequence;
            result.first_frame_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - began).count();
        }
        result.last = sequence;
        result.max_lag = std::max(result.max_lag, lag);
        ++result.frames;
    }
    result.stop_ms = receiver.stop();
    if (result.frames != 20 || result.marker_errors || result.stop_ms > 2000)
    {
        std::cerr << "{\"failure\":\"receiver budget\",\"decoded_frames\":" << result.frames
                  << ",\"marker_errors\":" << result.marker_errors
                  << ",\"first_source\":" << result.first << ",\"last_source\":" << result.last
                  << ",\"first_frame_ms\":" << result.first_frame_ms
                  << ",\"stop_ms\":" << result.stop_ms << "}\n";
        throw std::runtime_error("receiver recovery/marker/stop budget failed");
    }
    return result;
}

void report(const Reception& r)
{
    std::cout << "{\"generation\":" << r.generation << ",\"join_source\":" << r.join_source
              << ",\"first_source\":" << r.first << ",\"last_source\":" << r.last
              << ",\"decoded_frames\":" << r.frames << ",\"max_lag_frames\":";
    if (r.lag_measured)
    {
        std::cout << r.max_lag;
    }
    else
    {
        std::cout << "null";
    }
    std::cout << ",\"lag_measured\":" << (r.lag_measured ? "true" : "false")
              << ",\"marker_errors\":" << r.marker_errors
              << ",\"first_frame_ms\":" << r.first_frame_ms << ",\"stop_ms\":" << r.stop_ms << '}';
}

std::string producer_graph(bool hardware, const std::string& host, unsigned port, unsigned frames)
{
    const std::string encoder = hardware ? "mpph265enc bps=1200000 gop=30 max-pending=4"
                                         : "videoconvert ! video/x-raw,format=I420 ! x265enc tune=zerolatency speed-preset=veryfast "
                                           "bitrate=1200 key-int-max=30";
    return "videotestsrc is-live=true num-buffers=" + std::to_string(frames)
           + " pattern=ball ! "
             "video/x-raw,format=NV12,width=640,height=360,framerate=30/1 ! identity name=stamp ! "
           + encoder
           + " ! h265parse config-interval=-1 ! "
             "video/x-h265,stream-format=byte-stream,alignment=au ! mpegtsmux alignment=7 ! "
             "queue max-size-buffers=16 max-size-bytes=1048576 max-size-time=500000000 ! "
             "srtsink uri=srt://"
           + host + ":" + std::to_string(port)
           + "?mode=listener wait-for-connection=false sync=false latency=80 poll-timeout=100";
}

void attach_marker(Pipeline& producer, SourceState& source)
{
    gst_video_info_set_format(&source.info, GST_VIDEO_FORMAT_NV12, 640, 360);
    auto* stamp = gst_bin_get_by_name(GST_BIN(producer.get()), "stamp");
    auto* pad = gst_element_get_static_pad(stamp, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, SourceState::stamp, &source, nullptr);
    gst_object_unref(pad);
    gst_object_unref(stamp);
}

void run(bool hardware, unsigned port)
{
    SourceState source;
    Pipeline producer(producer_graph(hardware, "127.0.0.1", port, 600));
    attach_marker(producer, source);
    producer.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    const auto first = receive(&producer, &source, hardware, "127.0.0.1", port, 1);
    const auto before = source.sequence.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(650));
    producer.check();
    const auto after = source.sequence.load();
    if (after <= before + 5)
    {
        throw std::runtime_error("producer stalled while receiver absent");
    }
    const auto second = receive(&producer, &source, hardware, "127.0.0.1", port, 2);
    const auto stop_ms = producer.stop();
    if (second.first <= first.last || source.failures || stop_ms > 2000)
    {
        throw std::runtime_error("source generation/stop verification failed");
    }
    std::cout << "{\"transport\":\"srt-loopback\",\"synthetic\":true,\"hardware\":"
              << (hardware ? "true" : "false") << ",\"first\":";
    report(first);
    std::cout << ",\"second\":";
    report(second);
    std::cout << ",\"source_advanced_without_receiver\":" << after - before
              << ",\"producer_stop_ms\":" << stop_ms << "}\n";
}

unsigned number(const char* text, unsigned min, unsigned max)
{
    const std::string value(text);
    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("invalid unsigned option");
    }
    const auto parsed = std::stoul(value);
    if (parsed < min || parsed > max)
    {
        throw std::invalid_argument("option outside probe bounds");
    }
    return static_cast<unsigned>(parsed);
}

void send(bool hardware, const std::string& host, unsigned port, unsigned seconds)
{
    SourceState source;
    Pipeline producer(producer_graph(hardware, host, port, seconds * fps + 1));
    attach_marker(producer, source);
    producer.start();
    const auto began = Clock::now();
    while (Clock::now() - began < std::chrono::seconds(seconds))
    {
        producer.check();
        if (source.failures)
        {
            throw std::runtime_error("source marker map failed");
        }
        std::cout << "{\"source_sequence\":" << source.sequence.load() << "}" << std::endl;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    const auto stop_ms = producer.stop();
    std::cout << "{\"source_sequence\":" << source.sequence.load()
              << ",\"stopped\":true,\"stop_ms\":" << stop_ms << "}" << std::endl;
    if (stop_ms > 2000 || source.failures)
    {
        throw std::runtime_error("source stop budget failed");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 6)
        {
            const std::string mode(argv[1]), backend(argv[2]), host(argv[3]);
            in_addr address{};
            if ((mode != "send" && mode != "receive") || (backend != "software" && backend != "mpp")
                || inet_pton(AF_INET, host.c_str(), &address) != 1 || address.s_addr == INADDR_ANY
                || address.s_addr == INADDR_BROADCAST || IN_MULTICAST(ntohl(address.s_addr)))
            {
                throw std::invalid_argument("invalid mode/backend/unicast IPv4 address");
            }
            const auto port = number(argv[4], 1024, 65535);
            const auto argument = number(argv[5], 1, mode == "send" ? 60 : 60000);
            gst_init(nullptr, nullptr);
            if (mode == "send")
            {
                send(backend == "mpp", host, port, argument);
            }
            else
            {
                const auto result =
                    receive(nullptr, nullptr, backend == "mpp", host, port, 1, argument);
                report(result);
                std::cout << '\n';
            }
            return 0;
        }
        if (argc != 3 || (std::string(argv[1]) != "software" && std::string(argv[1]) != "mpp"))
        {
            throw std::invalid_argument("usage: srt_recovery_probe software|mpp LOOPBACK_PORT; or "
                                        "send|receive software|mpp IPv4 PORT SECONDS|MIN_SOURCE");
        }
        const std::string port_text(argv[2]);
        std::size_t consumed = 0;
        const auto port = std::stoul(port_text, &consumed);
        if (consumed != port_text.size() || port < 1024 || port > 65535)
        {
            throw std::invalid_argument("invalid port");
        }
        gst_init(nullptr, nullptr);
        run(std::string(argv[1]) == "mpp", static_cast<unsigned>(port));
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
