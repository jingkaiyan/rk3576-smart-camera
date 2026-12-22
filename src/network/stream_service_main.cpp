#include "viewer_budget.hpp"
#include "media_stream.hpp"
#include "encoded_pool.hpp"
#include "network_rate.hpp"
#include <gst/gst.h>
#include "shared_audio_source.hpp"
#include "shared_video_encoder.hpp"
#include "shared_video_source.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace
{
using namespace rkrobot;
using namespace std::chrono_literals;
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

struct Arguments
{
    StreamOptions stream;
    unsigned seconds{}, bitrate{4000000}, minimum{500000}, fps{60};
    bool microphone{}, feed_only{};
};

Arguments parse(int argc, char** argv)
{
    if (argc < 2 || (argc < 3 && std::string(argv[1]) != "feed"))
    {
        throw std::invalid_argument("Missing stream direction or endpoint");
    }
    Arguments result;
    const std::string direction = argv[1];
    result.feed_only = direction == "feed";
    if (!result.feed_only && direction != "publish" && direction != "pull")
    {
        throw std::invalid_argument("Invalid direction");
    }
    result.stream.direction =
        direction == "pull" ? StreamDirection::Pull : StreamDirection::Publish;
    int first_option = 3;
    if (result.feed_only)
    {
        first_option = 2;
        if (!std::getenv("RKROBOT_AU_POOL"))
            throw std::invalid_argument("Local feed requires RKROBOT_AU_POOL");
    }
    else if (std::string(argv[2]) == "--endpoint-file")
    {
        if (argc < 4)
        {
            throw std::invalid_argument("Missing endpoint file");
        }
        std::ifstream input(argv[3]);
        char line[1026]{};
        if (!input.getline(line, sizeof(line)))
        {
            throw std::invalid_argument("Unreadable or oversized endpoint file");
        }
        result.stream.endpoint = line;
        if (!result.stream.endpoint.empty() && result.stream.endpoint.back() == '\r')
        {
            result.stream.endpoint.pop_back();
        }
        if (input.peek() != std::char_traits<char>::eof())
        {
            throw std::invalid_argument("Endpoint file must contain one line");
        }
        first_option = 4;
    }
    else
    {
        result.stream.endpoint = argv[2];
    }
    result.stream.continuous = true;
    result.stream.graceful_stop = true;
    result.stream.capture.input = RecordingInput::K7Imx415;
    result.stream.capture.video_gop = 60;
    for (int i = first_option; i < argc; ++i)
    {
        const std::string option = argv[i];
        if (option == "--microphone")
        {
            result.microphone = true;
            continue;
        }
        if (++i == argc)
        {
            throw std::invalid_argument("Missing numeric option");
        }
        std::size_t used = 0;
        const auto value = std::stoul(argv[i], &used);
        if (used != std::string(argv[i]).size() || value > 24000000)
        {
            throw std::invalid_argument("Invalid number");
        }
        if (option == "--seconds" && value <= 3600)
        {
            result.seconds = value;
        }
        else if (option == "--bitrate")
        {
            result.bitrate = value;
        }
        else if (option == "--fps" && (value == 30 || value == 60))
        {
            result.fps = value;
        }
        else if (option == "--minimum")
        {
            result.minimum = value;
        }
        else
        {
            throw std::invalid_argument("Unknown option");
        }
    }
    const char* size = std::getenv("RKROBOT_UPLINK_SIZE");
    const bool uhd60 = direction != "pull" && size && std::string(size) == "2160p"
                       && result.fps == 60;
    if (!uhd60 && result.bitrate > 20000000)
        throw std::invalid_argument("24 Mbps requires the 2160p60 publisher");
    // Keep the short join interval outside the shared selfpath profile.
    result.stream.capture.video_gop = (uhd60 || (size && std::string(size) == "1080p" && result.fps == 60))
                                         && (!uhd60 || !std::getenv("K7_AUX_SOCKET")) ? 30 : result.fps;
    if (!result.feed_only)
        validate_stream_options(result.stream);
    return result;
}

bool retryable(const StreamSnapshot& state, bool pulling)
{
    const auto& error = state.last_error;
    if (error.factory == "srtsink" || error.factory == "srtsrc")
    {
        return error.domain == "resource";
    }
    if (error.reason != MediaFailureReason::None)
    {
        return true;
    }
    if (pulling && error.domain == "stream")
    {
        return true; // Re-enter at fresh codec headers after loss.
    }
    if (pulling && state.detail == "EOS before both media tracks progressed")
    {
        return true;
    }
    return error.factory.empty()
           && (state.detail == "stream startup progress deadline exceeded"
               || state.detail == "media progress stalled"
               || state.detail
                      == "network backpressure limit reached; restart at fresh keyframe required");
}

void report(const StreamSnapshot& state,
            const char* phase,
            std::uint64_t attempt,
            unsigned bitrate,
            std::uint64_t raw,
            unsigned retries,
            const SharedEncoderProgress& encoder)
{
    if (g_strcmp0(g_getenv("K7_AI_ADAPTIVE"), "1") == 0) {
        const auto line = std::to_string(gst_util_get_timestamp()) + " " + std::to_string(raw)
            + " " + std::to_string(encoder.input.frames) + " " + std::to_string(encoder.output.frames);
        g_file_set_contents("/run/rk3576-monitor/encoder.progress",line.c_str(),line.size(),nullptr);
    }
    const auto& net = state.network;
    std::cout << "{\"event\":\"stream_status\",\"phase\":\"" << phase
              << "\",\"attempt\":" << attempt << ",\"retries\":" << retries
              << ",\"bitrate\":" << bitrate << ",\"raw_frames\":" << raw
              << ",\"encoder_input_frames\":" << encoder.input.frames
              << ",\"encoder_output_frames\":" << encoder.output.frames
              << ",\"video\":" << state.video_buffers << ",\"audio\":" << state.audio_buffers
              << ",\"transport\":" << state.transport_buffers
              << ",\"queue_bytes\":" << net.queue_bytes
              << ",\"queue_ms\":" << net.queue_time_ns / 1000000 << ",\"rtt_ms\":" << net.rtt_ms
              << ",\"capacity_mbps\":" << net.bandwidth_mbps << ",\"lost\":" << net.lost
              << ",\"sent_bytes\":" << net.bytes << ",\"retransmissions\":" << net.retransmissions << ",\"dropped\":" << net.dropped
              << "}" << std::endl;
}

unsigned network_video_budget(unsigned target, unsigned minimum)
{
    // Input is total uplink capacity; reserve 15% for audio, headers and recovery.
    const char* setting = std::getenv("RKROBOT_UPLINK_CAPACITY_BPS");
    if (!setting)
    {
        return target;
    }
    const unsigned long capacity = std::stoul(setting);
    if (capacity < minimum || capacity > 1000000000)
    {
        throw std::invalid_argument("Invalid uplink capacity");
    }
    unsigned reserved = 0;
    std::chrono::steady_clock::rep tick = 0;
    std::ifstream state("/run/rk3576-monitor/substream.bps");
    if (state >> tick >> reserved)
    {
        auto written = Clock::time_point(Clock::duration(tick));
        auto age = Clock::now() - written;
        if (age < 0s || age > 4s)
        {
            reserved = 0;
        }
    }
    unsigned usable = static_cast<unsigned>(capacity * 85 / 100);
    return std::min(target, std::max(minimum, usable - std::min(usable, reserved)));
}

bool active_lease(const char* file)
{
    gint64 until = 0;
    std::ifstream in(file);
    return (in >> until) && until > g_get_monotonic_time();
}

int serve(Arguments args)
{
    const bool publishing = args.stream.direction == StreamDirection::Publish;
    // Condition the physical MIC once, for the SRT publisher.
    if (publishing && args.microphone)
        g_setenv("RKROBOT_MIC_PROFILE", "k7-live", TRUE);
    const char* pool = std::getenv("RKROBOT_AU_POOL");
    const auto codec = SharedVideoEncoder::configured_codec();
    const bool hevc = codec == SharedVideoEncoder::Codec::Hevc;
    NetworkRate rate(args.bitrate, args.minimum);
    std::shared_ptr<SharedVideoSource> source;
    std::shared_ptr<SharedAudioSource> audio;
    std::shared_ptr<SharedVideoEncoder> encoder;
    if (publishing)
    {
        const char* socket = std::getenv("RKROBOT_DMA_SOCKET");
        if (!socket || !*socket)
        {
            throw std::runtime_error("Publishing requires the shared DMA capture service");
        }
        const char* size = std::getenv("RKROBOT_UPLINK_SIZE");
        const bool uhd = size && std::string(size) == "2160p";
        const char* profile =
            uhd ? (args.fps == 30 ? "4k30" : "4k60") : (args.fps == 30 ? "1080p" : "1080p60");
        try
        {
            source = std::make_shared<SharedVideoSource>(true, profile);
            if (!(args.microphone && std::getenv("K7_DEMAND")))
                audio = std::make_shared<SharedAudioSource>(args.microphone, args.microphone);
            encoder = std::make_shared<SharedVideoEncoder>(source, rate.bitrate(),
                args.stream.capture.video_gop,
                codec);
        }
        catch (const std::exception& error)
        {
            std::cerr << "Local capture initialization: " << error.what() << std::endl;
            throw;
        }
        std::cout << "event=publisher_profile fps=" << args.fps << " bitrate=" << rate.bitrate()
                  << " gop=" << encoder->gop() << std::endl;
        args.stream.capture.shared_video = source;
        args.stream.capture.shared_audio = audio;
        args.stream.capture.shared_encoder = encoder;
    }
    std::shared_ptr<EncodedPool> writer;
    std::shared_ptr<void> pool_subscription;
    const bool isolated_events = pool && std::string(pool)=="k7-events-v1";
    if (publishing && pool)
    {
        writer = std::make_shared<EncodedPool>(pool);
        pool_subscription = encoder->observe([writer, hevc, isolated_events](GstBuffer* au, uint64_t base) {
            writer->publish(au, hevc, isolated_events ? base : 0);
        });
    }
    std::unique_ptr<rkrobot::GstStream> backend;
    StreamSnapshot state;
    Operation operation{"stream-service", 1, 0};
    std::uint64_t attempt = 0, previous_video = 0, previous_transport = 0;
    unsigned failures = 0, retries = 0;
    bool stopping = false, ever_running = false;
    const auto began = Clock::now();
    const bool demand = publishing && !args.feed_only &&  std::getenv("K7_DEMAND");
    bool upload = !demand;
    ViewerBudget viewer;
    bool direct = false, requested_direct = false;
    bool pre_roll = writer && !isolated_events;
    const auto exclusive = [&] {
        if (direct || pre_roll || std::getenv("K7_PREROLL")) return false;
        return !demand || !active_lease("/run/rk3576-srt/shared");
    };
    bool encoding = true;
    bool draining = false;
    auto next_check = began;
    auto retry_at = began, report_at = began;
    std::optional<Clock::time_point> stable_since;
    for (;;)
    {
        const auto now = Clock::now();
        if (demand && !stopping && now >= next_check)
        {
            next_check = now + 100ms;
            upload = active_lease("/run/rk3576-srt/uplink");
            requested_direct = !upload && active_lease("/run/rk3576-srt/direct");
            upload = upload || requested_direct;
            if ((!upload || requested_direct != direct) && backend && !draining)
            {
                backend->cancel(operation);
                draining = true;
            }
            // Retain the local AU owner for event pre-roll even without remote viewers.
            if(isolated_events)pre_roll=active_lease("/run/rk3576-monitor/preroll");
            bool needed = upload || backend || pre_roll || std::getenv("K7_PREROLL");
            if (needed != encoding)
            {
                encoder->set_demand(needed);
                encoding = needed;
                std::cout << "event=encoder_demand enabled=" << encoding << std::endl;
            }
        }
        if (encoder)
        {
            try
            {
                encoder->check(writer && writer->needs_keyframe());
            }
            catch (const std::exception& e)
            {
                std::cerr << "Encoder: " << e.what() << std::endl;
                throw;
            }
        }
        // A live lease owns capture. Keep it through route changes until the old backend joins.
        if (demand && args.microphone && !backend && !upload && audio) {
            args.stream.capture.shared_audio.reset();
            audio.reset();
        }
        if (audio)
        {
            audio->check();
        }
        if (!stopping
            && (interrupted || (args.seconds && now - began >= std::chrono::seconds(args.seconds))))
        {
            stopping = true;
            if (backend)
            {
                backend->cancel(operation);
            }
        }
        if (stopping && !backend)
        {
            break;
        }
        if (upload && !args.feed_only && !backend && now >= retry_at)
        {
            operation.generation = ++attempt;
            rate.new_attempt();
            previous_video = previous_transport = 0;
            state = {};
            direct = requested_direct;
            args.stream.direct_output = direct;
            std::cout << "event=publish_route path=" << (direct ? "local" : "server") << std::endl;
            if (demand && args.microphone && !audio) {
                audio = std::make_shared<SharedAudioSource>(true, true);
                args.stream.capture.shared_audio = audio;
            }
            backend = std::make_unique<rkrobot::GstStream>(args.stream);
            Spec spec;
            spec.duration_ms = 0;
            if (!backend->start(operation, spec))
            {
                throw std::runtime_error("Stream attempt rejected");
            }
            std::cout << "event=network_attempt attempt=" << attempt << std::endl;
        }
        if (backend)
        {
            const auto events = backend->poll();
            state = backend->snapshot();
            for (const auto& event : events)
            {
                if (event.kind == EventKind::Started)
                {
                    ever_running = true;
                    stable_since = now;
                }
                if (event.kind == EventKind::Failed || event.kind == EventKind::Completed
                    || event.kind == EventKind::Stopped)
                {
                    const bool recover =
                        event.kind == EventKind::Completed || retryable(state, !publishing);
                    backend.reset(); // NULL/join releases network subscriptions, never the camera
                                     // owner.
                    if (stopping)
                    {
                        break;
                    }
                    if (draining)
                    {
                        draining = false;
                        failures = 0;
                        stable_since.reset();
                        retry_at = now;
                        break;
                    }
                    if (!recover)
                    {
                        std::cerr << "event=media_failure factory=" << state.last_error.factory
                                  << " domain=" << state.last_error.domain
                                  << " code=" << state.last_error.code << std::endl;
                        throw std::runtime_error("Non-network media failure");
                    }
                    ++retries;
                    stable_since.reset();
                    if (publishing && ever_running && exclusive())
                    {
                        const auto target = rate.failed(now);
                        encoder->set_bitrate(network_video_budget(target, args.minimum), nullptr);
                    }
                    const auto delay = 500ms * (1u << std::min(failures, 3u));
                    failures = std::min(failures + 1, 8u);
                    retry_at = now + delay;
                    std::cout << "event=network_retry attempt=" << attempt
                              << " delay_ms=" << delay.count()
                              << " factory=" << state.last_error.factory
                              << " domain=" << state.last_error.domain
                              << " reason=" << static_cast<int>(state.last_error.reason)
                              << " bitrate=" << rate.bitrate() << std::endl;
                    break;
                }
            }
        }
        if (stable_since && now - *stable_since >= 20s)
        {
            failures = 0;
        }
        if (now >= report_at)
        {
            if (demand && !backend && !upload && !pre_roll && encoder->bitrate() != args.bitrate)
            {
                rate = NetworkRate(args.bitrate, args.minimum);
                encoder->set_bitrate(args.bitrate, nullptr);
            }
            if (publishing && direct && backend && state.phase=="Running" && !stopping && !draining)
            {
                long long until=0,ready=0;
                int height=0,peers=0,profile=0;
                unsigned long long blocks=0;
                std::string epoch,metric,seen;
                const auto tick=g_get_monotonic_time();
                std::ifstream lease("/run/rk3576-srt/direct");
                lease>>until>>height>>epoch>>metric;
                const bool solo=height==2160 && until>tick && !pre_roll && (isolated_events || !std::getenv("K7_PREROLL"))
                    && !active_lease("/run/rk3576-srt/shared")
                    && (std::ifstream("/run/rk3576-srt/ready")>>ready>>profile>>peers>>blocks>>seen)
                    && ready<=tick && tick-ready<800000 && peers==1 && profile==height && seen==epoch;
                const auto target=viewer.update(tick,until-12000000,solo?epoch:"",metric,
                                                encoder->bitrate(),args.minimum,args.bitrate);
                if(target!=encoder->bitrate()){
                    encoder->set_bitrate(target,nullptr);
                    std::cout<<"event=viewer_budget bps="<<target<<" solo="<<solo<<std::endl;
                }
                rate.new_attempt();
            }
            else if (publishing && backend && state.phase == "Running" && !stopping && exclusive())
            {
                const bool progress = state.video_buffers > previous_video
                                      && state.transport_buffers > previous_transport;
                rate.observe(state.network, progress, now);
                const unsigned target = network_video_budget(rate.bitrate(), args.minimum);
                if (target != encoder->bitrate())
                {
                    encoder->set_bitrate(target, nullptr);
                    std::cout << "event=bitrate_change bitrate=" << target << std::endl;
                }
            }
            else if (publishing)
            {
                rate.new_attempt(); // Shared or offline time cannot count toward recovery.
            }
            previous_video = state.video_buffers;
            previous_transport = state.transport_buffers;
            const auto raw = source ? source->snapshot().frames : 0;
            report(state,
                   stopping  ? "Stopping"
                   : demand && !upload && !backend ? (encoding ? "LocalFeed" : "Idle")
                   : args.feed_only ? "LocalFeed"
                  : backend ? state.phase.c_str()
                             : "Offline",
                   attempt,
                   encoder ? encoder->bitrate() : 0,
                   raw,
                   retries,
                   encoder ? encoder->progress() : SharedEncoderProgress{});
            report_at = now + 1s;
        }
        std::this_thread::sleep_for(20ms);
    }
    report(state,
           "Stopped",
           attempt,
           encoder ? encoder->bitrate() : 0,
           source ? source->snapshot().frames : 0,
           retries,
           encoder ? encoder->progress() : SharedEncoderProgress{});
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        return serve(parse(argc, argv));
    }
    catch (const std::exception&)
    {
        // Neither endpoint credentials nor arbitrary library text enter status logs.
        std::cerr << "event=fatal_configuration_or_media_source\n"
                  << "usage: stream_service feed | (publish|pull URL|--endpoint-file PATH) [--seconds N] "
                     "[--bitrate BPS] "
                     "[--minimum BPS] [--fps 30|60] [--microphone]\n";
        return 1;
    }
}
