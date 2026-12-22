#include "media_recorder.hpp"
#include <gst/gst.h>
#include "recording_catalog.hpp"
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
using namespace rkrobot;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

template <class Predicate> void until(Predicate ready)
{
    const auto end = std::chrono::steady_clock::now() + 12s;
    while (!ready())
    {
        require(std::chrono::steady_clock::now() < end, "segment test deadline");
        std::this_thread::sleep_for(5ms);
    }
}

void idle(RecordingCatalog& catalog)
{
    until(
        [&]
        {
            auto s = catalog.snapshot();
            return s.phase != "Starting" && !s.pending;
        });
}

RecorderOptions options(RecordingCatalog& catalog, bool deny)
{
    RecorderOptions result;
    result.segment_ms = 1000;
    result.storage = {4u * 1024 * 1024, 32u * 1024 * 1024, 0};
    auto policy = RecordingRetentionPolicy{};
    policy.storage = result.storage;
    result.segment_maintenance = [&catalog, policy, deny](bool next, const std::string& name)
    {
        auto result = catalog.maintain(policy, next, name);
        if (result.passed && deny && next && !name.empty())
        {
            return RecordingRetentionResult{false, "injected_retention_refusal", {}};
        }
        return result;
    };
    return result;
}

RecordingSnapshot run(const fs::path& path, bool deny)
{
    fs::create_directory(path);
    ::chmod(path.c_str(), 0700);
    RecordingCatalog catalog(path);
    idle(catalog);
    GstRecorder recorder(path, options(catalog, deny));
    const Operation operation{"segments", 1, 1};
    require(recorder.start(operation, Spec{600, 1000, 0}), "segment start");
    bool done = false;
    until(
        [&]
        {
            const auto state = recorder.snapshot();
            if (!deny && state.segments_completed >= 2)
            {
                recorder.stop(operation);
            }
            for (const auto& event : recorder.poll())
            {
                if (event.kind == EventKind::Completed || event.kind == EventKind::Failed)
                {
                    std::cerr << "terminal " << event.detail << "\n";
                    done = true;
                    require((event.kind == EventKind::Completed) == !deny,
                            "terminal classification");
                }
            }
            return done;
        });
    auto state = recorder.snapshot();
    idle(catalog);
    require(catalog.snapshot().ready == state.segments_completed, "indexed segment count");
    require(state.timestamp_errors == 0, "invalid segment timestamps");
    if (deny)
    {
        require(state.segments_completed == 1
                    && state.segment_error == "injected_retention_refusal",
                "prior segment lost");
    }
    else
    {
        require(state.segments_completed >= 3, "too few completed segments");
        for (const auto& segment : state.segments)
        {
            require(segment.end_pts > segment.start_pts, "mixed timestamp axes");
        }
    }
    return state;
}

void crash(const fs::path& path)
{
    fs::create_directory(path);
    ::chmod(path.c_str(), 0700);
    const auto pid = ::fork();
    require(pid >= 0, "fork failed");
    if (pid == 0)
    {
        ::execl("/proc/self/exe",
                "recorder_segments_test",
                "--crash-child",
                path.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    bool killed = false;
    try
    {
        until(
            [&]
            {
                unsigned ready = 0, partial = 0;
                for (const auto& entry : fs::directory_iterator(path))
                {
                    if (entry.path().extension() == ".mp4")
                    {
                        ++ready;
                    }
                    if (entry.path().extension() == ".partial" && entry.file_size() > 0
                        && !fs::exists(entry.path().parent_path() / entry.path().stem()))
                    {
                        ++partial;
                    }
                }
                return ready >= 1 && partial >= 1;
            });
        require(::kill(pid, SIGKILL) == 0, "child kill failed");
        killed = true;
        int status = 0;
        require(::waitpid(pid, &status, 0) == pid && WIFSIGNALED(status), "crash wait");
    }
    catch (...)
    {
        if (!killed)
        {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
        throw;
    }
    RecordingCatalog catalog(path);
    idle(catalog);
    require(catalog.snapshot().ready >= 1 && catalog.snapshot().partial >= 1
                && catalog.snapshot().orphan == 0,
            "crash publication/index recovery");
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string(argv[1]) == "--crash-child")
    {
        RecordingCatalog catalog(argv[2]);
        idle(catalog);
        GstRecorder recorder(argv[2], options(catalog, false));
        recorder.start({"crash", 1, 1}, Spec{600, 1000, 0});
        for (;;)
        {
            recorder.poll();
            std::this_thread::sleep_for(10ms);
        }
    }

    char pattern[] = "/tmp/rk-segments-XXXXXX";
    const auto* directory = ::mkdtemp(pattern);
    if (!directory)
    {
        return 1;
    }
    const fs::path root = directory;
    try
    {
        run(root / "continuous", false);
        run(root / "refused", true);
        crash(root / "crash");
        gst_deinit();
        fs::remove_all(root);
        std::cout
            << "PASS segments: continuous EOS, refusal preserves prior media, SIGKILL recovery\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << " fixture=" << root << '\n';
        return 1;
    }
}
