#include "recording_export.hpp"
#include "recording_catalog.hpp"
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using namespace rkrobot;
using namespace std::chrono_literals;
const std::string artifact = "recording-export-1-1.mp4";

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

void write(const fs::path& path, const std::string& data)
{
    std::ofstream file(path, std::ios::binary);
    file.write(data.data(), data.size());
    require(bool(file), "fixture write failed");
}

std::string read(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

template <class Predicate> void until(Predicate done)
{
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!done())
    {
        require(std::chrono::steady_clock::now() < end, "export fixture timeout");
        std::this_thread::sleep_for(5ms);
    }
}

struct Fixture
{
    fs::path root, source;
    std::string bytes;

    Fixture()
    {
        char pattern[] = "/tmp/rk-export-XXXXXX";
        const auto* created = ::mkdtemp(pattern);
        require(created, "fixture unavailable");
        root = created;
        source = root / "source";
        fs::create_directory(source);
        ::chmod(source.c_str(), 0700);
        bytes.resize(196731);
        for (std::size_t i = 0; i < bytes.size(); ++i)
        {
            bytes[i] = char((i * 17) % 251);
        }
        write(source / artifact, bytes);
        RecordingCatalog catalog(source);
        until(
            [&]
            {
                return catalog.snapshot().phase != "Starting";
            });
        require(catalog.index_committed(artifact), "index fixture rejected");
        until(
            [&]
            {
                return catalog.snapshot().pending == 0;
            });
        require(catalog.snapshot().ready == 1, "fixture not indexed");
    }

    ~Fixture()
    {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }

    std::shared_ptr<RecordingFile> open()
    {
        RecordingCatalog catalog(source);
        until(
            [&]
            {
                return catalog.snapshot().phase != "Starting";
            });
        auto request = catalog.open_committed(artifact);
        require(bool(request), "open request rejected");
        std::optional<RecordingOpenResult> result;
        until(
            [&]
            {
                result = request->take();
                return bool(result);
            });
        require(bool(result->file), "source could not open");
        return result->file;
    }
};

RecordingExportSnapshot run(RecordingExporter& exporter, Fixture& fixture, const fs::path& target)
{
    require(exporter.start(fixture.open(), target), "export start rejected");
    until(
        [&]
        {
            return !exporter.snapshot().active;
        });
    return exporter.snapshot();
}

void normal_and_boundaries()
{
    Fixture fixture;
    RecordingExporter exporter;
    auto done = run(exporter, fixture, fixture.root / "good");
    require(done.phase == "Completed" && done.published && done.copied == fixture.bytes.size()
                && done.verified == done.size && done.sha256.size() == 64
                && read(done.target) == fixture.bytes,
            "complete export differs from source");
    const auto digest = done.sha256;
    auto conflict = run(exporter, fixture, fixture.root / "good");
    require(conflict.phase == "Failed" && conflict.reason == "target_exists"
                && read(done.target) == fixture.bytes,
            "collision overwrote destination");
    auto repeated = run(exporter, fixture, fixture.root / "again");
    require(repeated.phase == "Completed" && repeated.sha256 == digest, "repeat export failed");
    RecordingExportPolicy full;
    full.reserve_bytes = UINT64_MAX;
    RecordingExporter denied(full);
    const auto no_room = run(denied, fixture, fixture.root / "full");
    require(no_room.reason == "space_insufficient" && !no_room.published
                && fs::is_empty(fixture.root / "full"),
            "space rejection created an output");
    fs::create_directory(fixture.root / "outside");
    fs::create_directory_symlink(fixture.root / "outside", fixture.root / "link");
    const auto linked = run(exporter, fixture, fixture.root / "link");
    require(linked.phase == "Failed" && fs::is_empty(fixture.root / "outside"),
            "destination symlink was followed");
}

void cancel_and_reader_lease()
{
    Fixture fixture;
    std::mutex mutex;
    std::condition_variable wake;
    bool entered = false, release = false;
    RecordingExportPolicy policy;
    policy.prefer_anonymous = false;
    RecordingExporter exporter(policy,
                               [&](RecordingExportStep step, int, const std::string&)
                               {
                                   if (step == RecordingExportStep::ChunkCopied)
                                   {
                                       std::unique_lock<std::mutex> lock(mutex);
                                       entered = true;
                                       wake.notify_all();
                                       require(wake.wait_for(lock,
                                                             5s,
                                                             [&]
                                                             {
                                                                 return release;
                                                             }),
                                               "copy gate release timeout");
                                   }
                               });
    require(exporter.start(fixture.open(), fixture.root / "cancel"), "cancel start rejected");
    {
        std::unique_lock<std::mutex> lock(mutex);
        require(wake.wait_for(lock,
                              3s,
                              [&]
                              {
                                  return entered;
                              }),
                "copy gate timeout");
    }
    require(!exporter.start(fixture.open(), fixture.root / "second"), "second worker started");
    RecordingCatalog owner(fixture.source);
    until(
        [&]
        {
            return owner.snapshot().phase != "Starting";
        });
    require(owner.remove_committed(artifact), "lease deletion not queued");
    until(
        [&]
        {
            return owner.snapshot().pending == 0;
        });
    require(owner.snapshot().delete_reason == "reader_busy", "export source was not protected");
    exporter.cancel();
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        wake.notify_all();
    }
    until(
        [&]
        {
            return !exporter.snapshot().active;
        });
    require(exporter.snapshot().phase == "Cancelled" && fs::is_empty(fixture.root / "cancel"),
            "cancel left a named partial or final file");
    require(owner.remove_committed(artifact), "delete after cancel rejected");
    until(
        [&]
        {
            return owner.snapshot().pending == 0;
        });
    require(owner.snapshot().delete_phase == "Completed", "cancel leaked the read lease");
}

void content_and_name_faults()
{
    {
        Fixture fixture;
        RecordingExporter exporter({},
                                   [](RecordingExportStep step, int fd, const std::string&)
                                   {
                                       if (step == RecordingExportStep::BeforeVerify)
                                       {
                                           require(::pwrite(fd, "bad", 3, 0) == 3, "tamper failed");
                                       }
                                   });
        const auto result = run(exporter, fixture, fixture.root / "hash");
        require(result.reason == "hash_mismatch" && !result.published
                    && fs::is_empty(fixture.root / "hash"),
                "bad copy was published");
    }
    {
        Fixture fixture;
        RecordingExporter exporter({},
                                   [&](RecordingExportStep step, int, const std::string&)
                                   {
                                       if (step == RecordingExportStep::BeforePublish)
                                       {
                                           write(fixture.source / artifact, "source changed");
                                       }
                                   });
        const auto result = run(exporter, fixture, fixture.root / "source-change");
        require(result.reason == "source_changed" && !result.published, "changed source published");
    }
    {
        Fixture fixture;
        const auto destination = fixture.root / "directory-change";
        RecordingExporter exporter({},
                                   [&](RecordingExportStep step, int, const std::string&)
                                   {
                                       if (step == RecordingExportStep::BeforePublish)
                                       {
                                           fs::rename(destination, fixture.root / "held-directory");
                                           fs::create_directory(destination);
                                           write(destination / "keep", "unrelated");
                                       }
                                   });
        const auto result = run(exporter, fixture, destination);
        require(result.reason == "directory_changed" && !result.published
                    && read(destination / "keep") == "unrelated",
                "directory replacement was not rejected");
    }
    {
        Fixture fixture;
        const auto destination = fixture.root / "temporary-change";
        RecordingExportPolicy policy;
        policy.prefer_anonymous = false;
        RecordingExporter exporter(policy,
                                   [&](RecordingExportStep step, int, const std::string& name)
                                   {
                                       if (step == RecordingExportStep::BeforePublish)
                                       {
                                           fs::rename(destination / name,
                                                      destination / "held-partial");
                                           write(destination / name, "unrelated");
                                       }
                                   });
        const auto result = run(exporter, fixture, destination);
        require(result.reason == "temporary_identity_changed" && result.partial_retained
                    && !result.published && read(destination / result.partial) == "unrelated",
                "foreign temporary entry was deleted or published");
    }
}

void publication_edges()
{
    for (bool anonymous : {false, true})
    {
        Fixture race;
        const auto destination = race.root / "racing-target";
        RecordingExportPolicy policy;
        policy.prefer_anonymous = anonymous;
        RecordingExporter task(policy,
                               [&](RecordingExportStep step, int, const std::string&)
                               {
                                   if (step == RecordingExportStep::BeforePublish)
                                   {
                                       write(destination / artifact,
                                             "unrelated concurrent destination");
                                   }
                               });
        const auto rejected = run(task, race, destination);
        require(rejected.reason == "target_exists" && !rejected.published
                    && read(destination / artifact) == "unrelated concurrent destination",
                "publication race overwrote an unrelated target");
    }
    Fixture fixture;
    RecordingExporter* running = nullptr;
    RecordingExporter exporter({},
                               [&](RecordingExportStep step, int, const std::string&)
                               {
                                   if (step == RecordingExportStep::Published)
                                   {
                                       running->cancel();
                                   }
                               });
    running = &exporter;
    auto result = run(exporter, fixture, fixture.root / "late-cancel");
    require(result.phase == "Completed" && read(result.target) == fixture.bytes,
            "late cancellation removed a complete file");
    RecordingExporter uncertain({},
                                [](RecordingExportStep step, int, const std::string&)
                                {
                                    if (step == RecordingExportStep::Published)
                                    {
                                        throw std::runtime_error("sync_boundary_fault");
                                    }
                                });
    result = run(uncertain, fixture, fixture.root / "uncertain");
    require(result.phase == "Uncertain" && result.published && read(result.target) == fixture.bytes,
            "uncertain publication was misreported or removed");
}

void process_failures()
{
    for (bool killed : {false, true})
    {
        Fixture fixture;
        const auto destination = fixture.root / "process";
        const auto process = ::fork();
        require(process >= 0, "fork unavailable");
        if (process == 0)
        {
            if (!killed)
            {
                ::signal(SIGXFSZ, SIG_IGN);

                const struct rlimit limit
                {
                    65536, 65536
                };

                require(::setrlimit(RLIMIT_FSIZE, &limit) == 0, "file-size limit failed");
            }
            RecordingExportPolicy policy;
            policy.prefer_anonymous = killed;
            RecordingExporter exporter(policy,
                                       [killed](RecordingExportStep step, int, const std::string&)
                                       {
                                           if (killed && step == RecordingExportStep::ChunkCopied)
                                           {
                                               ::_exit(80);
                                           }
                                       });
            const auto result = run(exporter, fixture, destination);
            ::_exit(result.phase == "Failed" && result.reason == "target_write_failed"
                            && fs::is_empty(destination)
                        ? 0
                        : 99);
        }
        int status{};
        require(::waitpid(process, &status, 0) == process, "wait failed");
        require(WIFEXITED(status) && WEXITSTATUS(status) == (killed ? 80 : 0),
                "process fault did not behave safely");
        require(!fs::exists(destination / artifact), "failed process published incomplete data");
    }
}
} // namespace

int main()
{
    try
    {
        normal_and_boundaries();
        cancel_and_reader_lease();
        content_and_name_faults();
        publication_edges();
        process_failures();
        std::cout
            << "PASS: export bytes/hash, no overwrite, space, cancel/lease, tamper/name faults, "
               "publication edges, real write failure and process exit\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
