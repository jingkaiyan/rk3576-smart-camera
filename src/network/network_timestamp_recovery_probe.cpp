#include "gst_shared_consumer.hpp"
#include "gst_av_sync_measurement.hpp"
#include "shared_video_source.hpp"
#include "media_stream.hpp"
#include "network_recovery.hpp"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;

void require(bool value, const char* detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}

void ready(const std::string& path, unsigned generation)
{
    const auto temporary = path + ".tmp";
    std::ofstream output(temporary);
    output << generation << '\n';
    output.close();
    require(bool(output), "Cannot write generation readiness");
    require(std::rename(temporary.c_str(), path.c_str()) == 0,
            "Cannot publish generation readiness");
}

struct Generation
{
    rkrobot::SharedVideoSnapshot input;
    rkrobot::GstAvSyncSnapshot consumer;
    bool retryable{false};
    unsigned video_subscribers{}, audio_subscribers{};
};

Generation run_generation(const rkrobot::StreamOptions& options,
                          const std::string& path,
                          unsigned generation,
                          bool expect_fault,
                          const rkrobot::NetworkRecovery* budget = nullptr)
{
    auto source =
        std::make_shared<rkrobot::SharedVideoSource>(options, rkrobot::SrtTiming::PreservePts);
    Generation result;
    {
        rkrobot::GstAvSyncMeasurement observation;
        rkrobot::GstSharedConsumer consumer;
        observation.attach(consumer.get());
        consumer.start(source);
        ready(path, generation);
        const auto deadline = Clock::now() + std::chrono::seconds(12);
        auto complete = deadline;
        bool finished = false;
        while (Clock::now() < deadline)
        {
            require(!budget || !budget->expired(Clock::now()), "Recovery outage budget expired");
            try
            {
                source->check();
            }
            catch (const std::exception&)
            {
                const auto fault = source->snapshot();
                if (!expect_fault || fault.timestamp_fault != "forward_jump")
                {
                    throw;
                }
                result.retryable = source->retryable_network_failure();
                finished = true;
                break;
            }
            consumer.check();
            const auto status = observation.snapshot(0, 40);
            if (!expect_fault && status.content.passed)
            {
                if (complete == deadline)
                {
                    complete = Clock::now() + std::chrono::milliseconds(400);
                }
                if (Clock::now() >= complete)
                {
                    finished = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        require(finished, "Timestamp recovery generation timed out");
        source->quiesce_network();
        consumer.stop();
        result.input = source->snapshot();
        result.consumer = observation.snapshot(0, 40);
    }
    const auto released = source->snapshot();
    result.video_subscribers = released.subscribers;
    result.audio_subscribers = released.audio_subscribers;
    require(!released.subscribers && !released.audio_subscribers,
            "Consumer subscriptions survived generation teardown");
    require(!released.delivery_errors && source->close(), "Input generation did not close cleanly");
    return result;
}
} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    try
    {
        rkrobot::StreamOptions options;
        options.direction = rkrobot::StreamDirection::Pull;
        std::string readiness;
        for (int index = 1; index < argc; ++index)
        {
            const std::string argument = argv[index];
            if (argument == "--k7")
            {
                options.capture.input = rkrobot::RecordingInput::K7Imx415;
            }
            else if ((argument == "--uri" || argument == "--ready-file") && index + 1 < argc)
            {
                (argument == "--uri" ? options.endpoint : readiness) = argv[++index];
            }
            else
            {
                throw std::runtime_error("Unknown or incomplete recovery probe argument");
            }
        }
        require(!readiness.empty(), "--ready-file is required");
        require(rkrobot::validate_stream_options(options) == rkrobot::StreamProtocol::Srt,
                "Wire timestamp recovery probe requires SRT");
        rkrobot::NetworkRecovery plan;
        plan.begin();
        const auto failed = run_generation(options, readiness, 1, true);
        require(failed.retryable && failed.input.timestamp_rejected > 0,
                "Wire timestamp fault was not classified as retryable");
        require(failed.consumer.video_frames >= 10 && failed.consumer.audio_buffers >= 10,
                "Fault arrived before useful initial media");
        require(failed.consumer.content.invalid_timestamps == 0
                    && failed.consumer.content.timestamp_regressions == 0,
                "Bad timestamps escaped into the first consumer");
        require(plan.schedule(Clock::now()), "Recovery plan rejected first retry");
        // Let the test owner stop the corrupt publisher before opening the new
        // listener. The replacement handshake is bounded and part of the budget.
        ready(readiness, 0);
        const auto replacement_deadline = Clock::now() + std::chrono::seconds(6);
        while (!std::ifstream(readiness + ".resume").good() && Clock::now() < replacement_deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        require(std::ifstream(readiness + ".resume").good(),
                "Publisher replacement deadline exceeded");
        const auto wait_deadline = Clock::now() + std::chrono::seconds(2);
        bool due = false;
        while (!due && Clock::now() < wait_deadline)
        {
            due = plan.take_retry(Clock::now());
            if (!due)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        require(due, "Bounded retry did not become due");
        const auto recovered = run_generation(options, readiness, 2, false, &plan);
        require(recovered.consumer.content.passed && recovered.input.timestamp_fault.empty()
                    && recovered.input.timestamp_rejected == 0,
                "Fresh source did not recover valid content");
        plan.progressed();
        const auto retries = plan.retries();
        plan.cancel();
        std::cout << "{\"scope\":\"SRT PES mutation, shared source and bounded recovery plan\","
                  << "\"fault\":\"" << failed.input.timestamp_fault << "\",\"retryable\":true"
                  << ",\"fault_rejected\":" << failed.input.timestamp_rejected
                  << ",\"first_video_frames\":" << failed.consumer.video_frames
                  << ",\"first_audio_buffers\":" << failed.consumer.audio_buffers
                  << ",\"first_consumer_timestamp_errors\":"
                  << failed.consumer.content.invalid_timestamps
                         + failed.consumer.content.timestamp_regressions
                  << ",\"source_instances\":2,\"retries\":" << retries << ",\"decoder\":\""
                  << recovered.input.decoder << "\""
                  << ",\"recovered_video_frames\":" << recovered.consumer.video_frames
                  << ",\"recovered_audio_buffers\":" << recovered.consumer.audio_buffers
                  << ",\"recovered_video_markers\":"
                  << recovered.consumer.content.video_markers_ms.size()
                  << ",\"recovered_audio_markers\":"
                  << recovered.consumer.content.audio_markers_ms.size()
                  << ",\"recovered_content_error_ms\":"
                  << *recovered.consumer.content.maximum_error_ms
                  << ",\"old_video_subscribers\":" << failed.video_subscribers
                  << ",\"old_audio_subscribers\":" << failed.audio_subscribers
                  << ",\"new_video_subscribers\":" << recovered.video_subscribers
                  << ",\"new_audio_subscribers\":" << recovered.audio_subscribers
                  << ",\"retry_wait_after_cancel\":" << (plan.waiting() ? "true" : "false")
                  << ",\"passed\":true}\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
