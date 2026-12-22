#include "media_control.hpp"
#include "media_recorder.hpp"
#include "shared_audio_source.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>
using namespace rkrobot;

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

void delay(unsigned ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void record(GstRecorder& recorder, unsigned generation)
{
    Operation operation{"shared-audio-test", generation, generation};
    require(recorder.start(operation, {150, 250}), "record start failed");
    const auto ready = Clock::now() + std::chrono::seconds(3);
    while (recorder.snapshot().phase != "Recording" && Clock::now() < ready)
    {
        recorder.poll();
        delay(5);
    }
    require(recorder.snapshot().phase == "Recording", "recording did not progress");
    delay(200);
    require(recorder.stop(operation), "graceful stop rejected");
    const auto done = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < done)
    {
        for (const auto& event : recorder.poll())
        {
            if (event.kind == EventKind::Completed)
            {
                require(event.committed, "artifact was not committed");
                const auto state = recorder.snapshot();
                require(state.timestamp_errors == 0 && state.encoded_audio_buffers > 0,
                        "shared audio timeline failed");
                require(state.pcm_input_buffers > 0 && state.pcm_gap_events == 0
                            && state.pcm_invalid_timestamps == 0,
                        "Recorder lost shared PCM before audio coverage");
                return;
            }
            require(event.kind != EventKind::Failed, event.detail.c_str());
        }
        delay(5);
    }
    throw std::runtime_error("record finish timeout");
}
} // namespace

int main()
{
    char pattern[] = "/tmp/rk-shared-audio-XXXXXX";
    auto* folder = mkdtemp(pattern);
    if (!folder)
    {
        return 1;
    }
    try
    {
        auto audio = std::make_shared<SharedAudioSource>(false, false);
        delay(150);
        auto before = audio->speech().samples;
        require(before > 0, "standalone voice has no PCM");
        RecorderOptions options;
        options.capture.shared_audio = audio;
        {
            GstRecorder recorder(folder, options);
            for (unsigned i = 1; i <= 3; ++i)
            {
                record(recorder, i);
                const auto stopped = audio->speech().samples;
                delay(150);
                require(audio->speech().samples > stopped, "record stop also stopped voice");
                audio->check();
            }
            const Operation cancelled{"shared-audio-test", 4, 4};
            require(recorder.start(cancelled, {150, 250}), "cancel case start failed");
            delay(100);
            recorder.cancel(cancelled);
            bool cancelled_done = false;
            const auto until = Clock::now() + std::chrono::seconds(3);
            while (!cancelled_done && Clock::now() < until)
            {
                for (const auto& event : recorder.poll())
                {
                    require(event.kind != EventKind::Failed, event.detail.c_str());
                    if (event.kind == EventKind::Stopped)
                    {
                        cancelled_done = true;
                    }
                }
                delay(5);
            }
            require(cancelled_done, "cancel case did not finish");
            before = audio->speech().samples;
            delay(150);
            require(audio->speech().samples > before, "cancellation stopped voice");
            record(recorder, 5);
        }
        before = audio->speech().samples;
        delay(150);
        require(audio->speech().samples > before, "recorder destruction stopped voice");
        require(audio->speech().errors == 0, "voice errors");
        audio.reset();
        std::filesystem::remove_all(folder);
        std::cout << "shared audio: three recorder restarts, continuous voice, valid timestamps\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        std::filesystem::remove_all(folder);
        return 1;
    }
}
