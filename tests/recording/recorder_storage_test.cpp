#include "media_recorder.hpp"
#include "shared_video_source.hpp"
#include "shared_audio_source.hpp"
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using namespace rkrobot;
using namespace std::chrono_literals;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

struct Outcome
{
    RecordingSnapshot media;
    bool committed{};
};

Outcome run(const fs::path& directory,
            const std::string& epoch,
            RecorderOptions options,
            bool expect_success)
{
    GstRecorder recorder(directory, options);
    const Operation operation{epoch, 1, 1};
    require(recorder.start(operation, Spec{600, 1000, 0}), "storage test start rejected");
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    bool stopping = false, done = false;
    Outcome result;
    while (!done && std::chrono::steady_clock::now() < deadline)
    {
        for (const auto& event : recorder.poll())
        {
            if (event.kind == EventKind::Completed || event.kind == EventKind::Failed
                || event.kind == EventKind::Stopped)
            {
                done = true;
                result.committed = event.committed;
            }
        }
        result.media = recorder.snapshot();
        if (expect_success && !stopping && result.media.encoded_video_buffers >= 25)
        {
            require(recorder.stop(operation), "graceful stop rejected");
            stopping = true;
        }
        std::this_thread::sleep_for(5ms);
    }
    require(done && result.committed == expect_success, "recording storage outcome mismatch");
    if (expect_success)
    {
        require(result.media.failure_reason.empty() && result.media.timestamp_errors == 0,
                "healthy recording failed integrity counters");
    }
    return result;
}

void print(std::ostream& output, const char* name, const Outcome& result)
{
    const auto& s = result.media;
    output << "{\"case\":\"" << name << "\",\"committed\":" << (result.committed ? "true" : "false")
           << ",\"artifact\":\"" << s.artifact << "\",\"failure_reason\":\"" << s.failure_reason
           << "\",\"encoded_video_buffers\":" << s.encoded_video_buffers
           << ",\"encoded_audio_buffers\":" << s.encoded_audio_buffers
           << ",\"checked_writes\":" << s.storage_checked_writes
           << ",\"allowed_end_bytes\":" << s.storage_allowed_end_bytes
           << ",\"file_limit_bytes\":" << s.storage_limit_bytes
           << ",\"used_before\":" << s.storage_used_before << "}";
}
} // namespace

int main(int argc, char** argv)
{
    fs::path output;
    const bool temporary = argc == 1;
    try
    {
        require(argc <= 2, "Usage: recorder_storage_test [NEW_PRIVATE_DIRECTORY]");
        if (temporary)
        {
            char pattern[] = "/tmp/rk-recorder-budget-XXXXXX";
            auto* path = ::mkdtemp(pattern);
            require(path != nullptr, "temporary output unavailable");
            output = path;
        }
        else
        {
            output = fs::absolute(argv[1]);
            require(!fs::exists(output), "output must be fresh");
            fs::create_directories(output);
        }
        ::chmod(output.c_str(), 0700);
        for (const auto* name : {"quota", "reserve", "limit"})
        {
            fs::create_directory(output / name);
            ::chmod((output / name).c_str(), 0700);
        }
        auto source = std::make_shared<SharedVideoSource>(false);
        auto audio = std::make_shared<SharedAudioSource>(false, false);
        RecorderOptions options;
        options.capture.shared_video = source;
        options.capture.shared_audio = audio;
        options.storage = {1024 * 1024, 1024 * 1024, 0};
        const auto fixture = output / "quota/recording-fixture-1-1.mp4";
        {
            std::ofstream file(fixture);
            file << std::string(64, 'x');
        }
        auto quota = run(output / "quota", "quota-denied", options, false);
        require(
            quota.media.failure_reason == "storage_quota" && quota.media.storage_checked_writes == 0
                && quota.media.encoded_video_buffers == 0 && quota.media.storage_used_before == 64,
            "directory quota did not reject before pipeline activity");
        options.storage.directory_bytes = 4 * 1024 * 1024;
        auto resumed = run(output / "quota", "quota-resumed", options, true);
        require(fs::file_size(fixture) == 64, "pre-existing fixture changed");
        options.storage.directory_bytes = 0;
        options.storage.reserve_bytes = UINT64_MAX;
        auto reserve = run(output / "reserve", "reserve-denied", options, false);
        require(reserve.media.failure_reason == "storage_reserve"
                    && reserve.media.encoded_video_buffers == 0,
                "reserve failure not classified");
        options.storage = {128, 0, 0};
        options.retain_failed_partials = true;
        auto limited = run(output / "limit", "file-limit", options, false);
        const auto partial = output / "limit/recording-file-limit-1-1.mp4.partial";
        require(limited.media.failure_reason == "storage_file_limit" && fs::exists(partial)
                    && fs::file_size(partial) <= 128
                    && limited.media.storage_allowed_end_bytes <= 128,
                "prewrite file cap overshot or published an invalid artifact");
        require(!fs::exists(output / "limit/recording-file-limit-1-1.mp4"),
                "failed cap file published");
        options.storage = {1024 * 1024, 4 * 1024 * 1024, 0};
        auto recovered = run(output / "limit", "file-limit-recovered", options, true);
        require(recovered.media.storage_used_before == fs::file_size(partial),
                "retained partial bypassed directory budget");
        const auto before = source->snapshot().frames;
        const auto deadline = std::chrono::steady_clock::now() + 1s;
        while (source->snapshot().frames < before + 6
               && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(5ms);
        }
        require(source->snapshot().frames >= before + 6 && source->snapshot().subscribers == 0,
                "storage failure stopped shared input or leaked subscribers");
        require(source->close(), "shared source close failed");
        std::ofstream file(output / "result.json");
        file << "{\"passed\":true,\"retained_partial_bytes\":" << fs::file_size(partial)
             << ",\"cases\":[";
        print(file, "quota-denied", quota);
        file << ',';
        print(file, "quota-resumed", resumed);
        file << ',';
        print(file, "reserve-denied", reserve);
        file << ',';
        print(file, "file-limit", limited);
        file << ',';
        print(file, "file-limit-recovered", recovered);
        file << "]}\n";
        file.close();
        require(bool(file), "result write failed");
        std::ifstream report(output / "result.json");
        std::cout << report.rdbuf();
        if (temporary)
        {
            fs::remove_all(output);
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        if (temporary && !output.empty())
        {
            std::error_code ignored;
            fs::remove_all(output, ignored);
        }
        return 1;
    }
}
