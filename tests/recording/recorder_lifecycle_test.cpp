#include "media_recorder.hpp"
#include <dirent.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace rkrobot;
#define REQUIRE(x)                                                                                 \
    do                                                                                             \
    {                                                                                              \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
namespace fs = std::filesystem;

static unsigned fds()
{
    auto* d = opendir("/proc/self/fd");
    REQUIRE(d);
    unsigned n = 0;
    while (readdir(d))
    {
        ++n;
    }
    closedir(d);
    return n;
}

static Event finish(GstRecorder& media, std::vector<EventKind>* seen = nullptr)
{
    const auto deadline = Clock::now() + std::chrono::seconds(7);
    while (Clock::now() < deadline)
    {
        for (const auto& event : media.poll())
        {
            if (seen)
            {
                seen->push_back(event.kind);
            }
            if (event.kind == EventKind::Completed || event.kind == EventKind::Stopped
                || event.kind == EventKind::Failed)
            {
                return event;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("recorder test watchdog");
}

static RecordingSnapshot wait_preview(GstRecorder& media, bool state)
{
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    while (Clock::now() < deadline)
    {
        const auto s = media.snapshot();
        if (s.preview_attached == state && !s.preview_pending)
        {
            return s;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("preview transition timed out");
}

int main()
{
    char pattern[] = "/tmp/rk-recorder-XXXXXX";
    const auto* name = mkdtemp(pattern);
    if (!name)
    {
        return 1;
    }
    const fs::path folder(name);
    try
    {
        GstRecorder media(folder.string(), {100000, 2000, RecordingFault::None});
        REQUIRE(media.start({"warmup", 1, 1}, {12, 20}));
        REQUIRE(finish(media).committed);
        const auto baseline = fds();
        const Operation graceful{"graceful", 42, 1};
        REQUIRE(media.start(graceful, {300, 500}));
        const auto ready = Clock::now() + std::chrono::seconds(2);
        while (media.snapshot().phase != "Recording" && Clock::now() < ready)
        {
            media.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(media.snapshot().phase == "Recording");
        REQUIRE(!media.stop({"stale", 42, 1}));
        REQUIRE(media.stop(graceful));
        REQUIRE(media.stop(graceful));
        const auto stopped = finish(media);
        REQUIRE(stopped.kind == EventKind::Completed && stopped.committed);
        REQUIRE(!stopped.artifact.empty());
        REQUIRE(fs::file_size(folder / stopped.artifact) > 0);
        REQUIRE(!media.stop(graceful));
        for (unsigned i = 0; i < 3; ++i)
        {
            REQUIRE(media.start({"cycle", i + 1, i + 1}, {12, 20}));
            REQUIRE(finish(media).committed);
            REQUIRE(fds() == baseline);
        }
        const Operation dynamic{"dynamic", 1, 1};
        REQUIRE(media.start(dynamic, {90, 150}));
        const auto until = Clock::now() + std::chrono::seconds(2);
        while (media.snapshot().phase != "Recording" && Clock::now() < until)
        {
            media.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(media.snapshot().phase == "Recording");
        for (int i = 0; i < 2; ++i)
        {
            REQUIRE(!media.preview({"old-epoch", 1, 1}, true));
            REQUIRE(media.preview(dynamic, true));
            wait_preview(media, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(230));
            REQUIRE(media.preview(dynamic, false));
            wait_preview(media, false);
        }
        std::vector<EventKind> seen;
        auto done = finish(media, &seen);
        REQUIRE(done.kind == EventKind::Completed && done.committed && !done.artifact.empty());
        auto s = media.snapshot();
        REQUIRE(s.phase == "Ready" && s.video_buffers == 90 && s.audio_buffers == 150);
        REQUIRE(s.preview_changes == 4 && s.preview_buffers > 0 && s.timestamp_errors == 0);
        REQUIRE(s.encoded_video_buffers == 90 && s.encoded_audio_buffers > 0);
        REQUIRE(fs::exists(folder / done.artifact)
                && !fs::exists(folder / (done.artifact + ".partial")));
        REQUIRE(std::find(seen.begin(), seen.end(), EventKind::Finalizing) != seen.end());
        const Operation cancelled{"cancelled", 1, 1};
        REQUIRE(media.start(cancelled, {90, 150}));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        media.cancel(cancelled);
        done = finish(media);
        REQUIRE(done.kind == EventKind::Stopped && !done.committed
                && media.snapshot().phase == "Cancelled");
        REQUIRE(fs::exists(folder / "recording-cancelled-1-1.mp4.partial"));
        REQUIRE(!fs::exists(folder / "recording-cancelled-1-1.mp4"));
        for (auto fault :
             {RecordingFault::StreamError, RecordingFault::IgnoreEos, RecordingFault::BeforeCommit})
        {
            const auto label = "fault-" + std::to_string(static_cast<int>(fault));
            GstRecorder broken(folder.string(), {0, 200, fault});
            REQUIRE(broken.start({label, 1, 1}, {15, 25}));
            done = finish(broken);
            REQUIRE(done.kind == EventKind::Failed && !done.committed);
            REQUIRE(!fs::exists(folder / ("recording-" + label + "-1-1.mp4")));
            REQUIRE(fs::exists(folder / ("recording-" + label + "-1-1.mp4.partial")));
        }
        RecorderOptions discard_options;
        discard_options.retain_failed_partials = false;
        for (const auto fault :
             {RecordingFault::StreamError, RecordingFault::IgnoreEos, RecordingFault::BeforeCommit})
        {
            discard_options.fault = fault;
            const auto label = "discard-fault-" + std::to_string(static_cast<int>(fault));
            GstRecorder discard(folder.string(), discard_options);
            REQUIRE(discard.start({label, 1, 1}, {15, 25}));
            const auto failed = finish(discard);
            REQUIRE(failed.kind == EventKind::Failed && !failed.committed);
            REQUIRE(discard.snapshot().partial_cleanup == "removed");
            REQUIRE(!fs::exists(folder / ("recording-" + label + "-1-1.mp4.partial")));
        }
        discard_options.fault = RecordingFault::None;
        {
            const auto foreign = folder / "recording-foreign-1-1.mp4.partial";
            {
                std::ofstream file(foreign);
                file << "foreign-evidence";
            }
            GstRecorder discard(folder.string(), discard_options);
            REQUIRE(discard.start({"foreign", 1, 1}, {15, 25}));
            REQUIRE(finish(discard).kind == EventKind::Failed);
            std::ifstream file(foreign);
            std::string value;
            file >> value;
            REQUIRE(value == "foreign-evidence");
        }
        {
            GstRecorder discard(folder.string(), discard_options);
            const Operation op{"discard-cancel", 1, 1};
            REQUIRE(discard.start(op, {90, 150}));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            discard.cancel(op);
            REQUIRE(finish(discard).kind == EventKind::Stopped);
            REQUIRE(discard.snapshot().partial_cleanup == "removed");
            REQUIRE(!fs::exists(folder / "recording-discard-cancel-1-1.mp4.partial"));
        }
        const auto collision = folder / "recording-collision-1-1.mp4";
        {
            std::ofstream existing(collision);
            existing << "existing-artifact";
        }
        REQUIRE(media.start({"collision", 1, 1}, {6, 10}));
        REQUIRE(finish(media).kind == EventKind::Failed);
        {
            std::ifstream existing(collision);
            std::string text;
            existing >> text;
            REQUIRE(text == "existing-artifact");
        }
        REQUIRE(!fs::exists(folder / "recording-collision-1-1.mp4.partial"));
        {
            GstRecorder early(folder.string());
            REQUIRE(early.start({"destructor", 1, 1}, {1800, 3000}));
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        REQUIRE(!fs::exists(folder / "recording-destructor-1-1.mp4"));
        std::cout << "recording lifecycle, dynamic preview, cancellation and commit: PASS\n";
        fs::remove_all(folder);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << "; evidence retained at " << folder << '\n';
        return 1;
    }
}
