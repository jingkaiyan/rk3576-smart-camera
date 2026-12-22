#include "recording_catalog.hpp"
#include "recording_delete.hpp"
#include "recording_read.hpp"
#include "recording_storage.hpp"
#include "recording_artifact_name.hpp"
#include <sqlite3.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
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
const std::string movie = "recording-delete-1-1.mp4";

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

struct Temporary
{
    fs::path path;

    Temporary()
    {
        char pattern[] = "/tmp/rk-delete-XXXXXX";
        const auto* created = ::mkdtemp(pattern);
        require(created, "fixture unavailable");
        path = created;
    }

    ~Temporary()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void write(const fs::path& path, const std::string& text = "original media")
{
    std::ofstream output(path);
    output << text;
    require(bool(output), "fixture write failed");
}

std::string read(const fs::path& path)
{
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), {}};
}

RecordingCatalogSnapshot idle(RecordingCatalog& catalog)
{
    const auto end = std::chrono::steady_clock::now() + 5s;
    for (;;)
    {
        auto state = catalog.snapshot();
        if (state.phase != "Starting" && state.pending == 0)
        {
            return state;
        }
        require(std::chrono::steady_clock::now() < end, "catalog timeout");
        std::this_thread::sleep_for(5ms);
    }
}

void seed(const fs::path& path)
{
    write(path / movie);
    write(path / "unrelated.txt", "keep unrelated");
    RecordingCatalog catalog(path);
    require(idle(catalog).phase == "Ready", "seed catalog unavailable");
    require(catalog.index_committed(movie), "seed index rejected");
    require(idle(catalog).ready == 1, "seed not indexed");
}

struct Database
{
    sqlite3* value{};

    explicit Database(const fs::path& path)
    {
        require(sqlite3_open((path / ".recordings.sqlite3").c_str(), &value) == SQLITE_OK,
                "test database unavailable");
        sqlite3_busy_timeout(value, 50);
        sql("PRAGMA synchronous=FULL; PRAGMA journal_mode=DELETE");
    }

    ~Database()
    {
        sqlite3_close(value);
    }

    void sql(const char* text)
    {
        require(sqlite3_exec(value, text, nullptr, nullptr, nullptr) == SQLITE_OK,
                "test SQL failed");
    }
};

std::shared_ptr<RecordingFile> open(RecordingCatalog& catalog)
{
    auto request = catalog.open_committed(movie);
    require(bool(request), "reader request rejected");
    const auto end = std::chrono::steady_clock::now() + 5s;
    for (;;)
    {
        if (auto result = request->take())
        {
            require(bool(result->file), "reader open failed");
            return result->file;
        }
        require(std::chrono::steady_clock::now() < end, "reader timeout");
        std::this_thread::sleep_for(5ms);
    }
}

RecordingCatalogSnapshot erase(RecordingCatalog& catalog)
{
    idle(catalog);
    require(catalog.remove_committed(movie), "deletion enqueue failed");
    return idle(catalog);
}

void guards_and_migration()
{
    Temporary fixture;
    seed(fixture.path);
    {
        Database database(fixture.path);
        database.sql("DROP TABLE recording_deletions; PRAGMA user_version=1");
    }
    RecordingCatalog catalog(fixture.path);
    require(idle(catalog).ready == 1 && read(fixture.path / movie) == "original media",
            "v1 migration changed media");
    require(!catalog.remove_committed("../recording-outside.mp4")
                && !catalog.remove_committed(movie + ".partial"),
            "unsafe name accepted");
    write(fixture.path / "recording-orphan-1.mp4");
    require(catalog.remove_committed("recording-orphan-1.mp4"), "orphan request not queued");
    require(idle(catalog).delete_reason == "not_indexed"
                && fs::exists(fixture.path / "recording-orphan-1.mp4"),
            "orphan was deleted");
    fs::rename(fixture.path / movie, fixture.path / "held.mp4");
    write(fixture.path / movie, "replacement");
    require(erase(catalog).delete_reason == "identity_changed"
                && read(fixture.path / movie) == "replacement",
            "replacement was deleted");
    fs::remove(fixture.path / movie);
    fs::create_symlink("held.mp4", fixture.path / movie);
    require(erase(catalog).delete_phase == "Rejected" && fs::is_symlink(fixture.path / movie),
            "symlink was deleted");
    fs::remove(fixture.path / movie);
    require(erase(catalog).delete_phase == "Rejected", "missing file accepted");
    fs::rename(fixture.path / "held.mp4", fixture.path / movie);
    const auto marker = fixture.path / recording_delete_marker(movie);
    write(marker, "unknown marker");
    require(erase(catalog).delete_reason == "marker_exists" && read(marker) == "unknown marker",
            "unknown marker overwritten");
    fs::remove(marker);
    const auto done = erase(catalog);
    require(done.delete_phase == "Completed" && done.ready == 0 && done.deleted == 1
                && !fs::exists(fixture.path / movie) && !fs::exists(marker),
            "normal delete failed");
    require(read(fixture.path / "unrelated.txt") == "keep unrelated", "unrelated file changed");
}

void active_leases()
{
    Temporary fixture;
    seed(fixture.path);
    std::shared_ptr<RecordingFile> first, second;
    {
        RecordingCatalog owner(fixture.path);
        idle(owner);
        first = open(owner);
        second = open(owner);
        require(erase(owner).delete_reason == "reader_busy", "active reader was deleted");
    }
    RecordingCatalog next(fixture.path);
    idle(next);
    require(erase(next).delete_reason == "reader_busy", "reader outliving catalog lost protection");
    first.reset();
    require(erase(next).delete_reason == "reader_busy", "second reader lost protection");
    second.reset();
    const int writer = ::open((fixture.path / ".recording-writer.lock").c_str(), O_RDWR);
    require(writer >= 0 && ::flock(writer, LOCK_EX | LOCK_NB) == 0, "writer fixture unavailable");
    require(erase(next).delete_reason == "writer_busy", "active writer was ignored");
    ::close(writer);
    require(erase(next).delete_phase == "Completed", "delete after release failed");
}

void database_failure()
{
    Temporary fixture;
    seed(fixture.path);
    RecordingCatalog catalog(fixture.path);
    idle(catalog);
    Database blocker(fixture.path);
    blocker.sql("BEGIN EXCLUSIVE");
    const auto state = erase(catalog);
    require(state.delete_phase == "Rejected" && fs::exists(fixture.path / movie),
            "SQL failure changed media or falsely reported success");
    blocker.sql("ROLLBACK");
    require(catalog.refresh(), "SQL recovery refresh failed");
    idle(catalog);
    require(erase(catalog).delete_phase == "Completed", "SQL recovery delete failed");
}

void crash(const fs::path& path, detail::RecordingDeleteStep step)
{
    const auto process = ::fork();
    require(process >= 0, "fork failed");
    if (process == 0)
    {
        Database database(path);
        const int directory = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        detail::RecordingDeletion deletion(directory,
                                           database.value,
                                           [step](detail::RecordingDeleteStep point)
                                           {
                                               if (point == step)
                                               {
                                                   ::_exit(70 + int(step));
                                               }
                                           });
        deletion.erase(movie);
        ::_exit(100);
    }
    int status{};
    require(::waitpid(process, &status, 0) == process, "wait failed");
    require(WIFEXITED(status) && WEXITSTATUS(status) == 70 + int(step), "crash point not reached");
}

void crash_recovery()
{
    for (auto step : {detail::RecordingDeleteStep::IntentCommitted,
                      detail::RecordingDeleteStep::SourceVerified,
                      detail::RecordingDeleteStep::Quarantined,
                      detail::RecordingDeleteStep::Unlinked})
    {
        Temporary fixture;
        seed(fixture.path);
        crash(fixture.path, step);
        {
            RecordingCatalog restarted(fixture.path);
            const auto state = idle(restarted);
            require(state.phase == "Ready" && state.ready == 0 && state.pending_deletions == 0
                        && state.recovered_deletions == 1,
                    "crash recovery failed");
        }
        RecordingCatalog again(fixture.path);
        require(idle(again).recovered_deletions == 0, "recovery was not idempotent");
        require(!fs::exists(fixture.path / movie)
                    && !fs::exists(fixture.path / recording_delete_marker(movie))
                    && read(fixture.path / "unrelated.txt") == "keep unrelated",
                "crash recovery removed unrelated data or left media behind");
    }
}

void source_swap_and_retry()
{
    Temporary fixture;
    seed(fixture.path);
    {
        Database database(fixture.path);
        const int directory = ::open(fixture.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        bool swapped = false;
        detail::RecordingDeletion deletion(
            directory,
            database.value,
            [&](detail::RecordingDeleteStep step)
            {
                if (step == detail::RecordingDeleteStep::SourceVerified && !swapped)
                {
                    swapped = true;
                    fs::rename(fixture.path / movie, fixture.path / "held.mp4");
                    write(fixture.path / movie, "new unrelated replacement");
                }
            });
        require(deletion.erase(movie).phase == "Pending", "swap was not detected");
        ::close(directory);
    }
    RecordingCatalog catalog(fixture.path);
    require(idle(catalog).pending_deletions == 1
                && read(fixture.path / movie) == "new unrelated replacement"
                && read(fixture.path / "held.mp4") == "original media",
            "swap removed data");
    fs::remove(fixture.path / movie);
    fs::rename(fixture.path / "held.mp4", fixture.path / movie);
    require(catalog.refresh(), "swap recovery refresh rejected");
    const auto recovered = idle(catalog);
    require(recovered.pending_deletions == 0 && recovered.recovered_deletions == 1,
            "restored original did not complete confirmed deletion");
}

void quarantine_budget_and_reader()
{
    Temporary fixture;
    seed(fixture.path);
    crash(fixture.path, detail::RecordingDeleteStep::Quarantined);
    const int directory = ::open(fixture.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    {
        RecordingStorageGuard storage(directory, {100, 114, 0});
        storage.begin();
        require(storage.snapshot().used_before == 14, "quarantine escaped directory budget");
    }
    const auto marker = fixture.path / recording_delete_marker(movie);
    const int reader = ::open(marker.c_str(), O_RDONLY | O_CLOEXEC);
    require(reader >= 0 && ::flock(reader, LOCK_SH | LOCK_NB) == 0,
            "recovery reader fixture failed");
    RecordingCatalog restarted(fixture.path);
    require(idle(restarted).pending_deletions == 1 && fs::exists(marker),
            "recovery ignored active reader");
    ::close(reader);
    require(restarted.refresh(), "reader recovery refresh rejected");
    require(idle(restarted).pending_deletions == 0 && !fs::exists(marker), "reader retry failed");
    ::close(directory);
}

void filesystem_failure_retry()
{
    if (::geteuid() == 0)
    {
        std::cout << "SKIP: permission denial requires an unprivileged test user\n";
        return;
    }
    Temporary fixture;
    seed(fixture.path);
    {
        Database database(fixture.path);
        const int directory = ::open(fixture.path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        detail::RecordingDeletion deletion(
            directory,
            database.value,
            [&](detail::RecordingDeleteStep step)
            {
                if (step == detail::RecordingDeleteStep::IntentCommitted)
                {
                    require(::chmod(fixture.path.c_str(), 0500) == 0, "permission fixture failed");
                }
            });
        const auto result = deletion.erase(movie);
        require(::chmod(fixture.path.c_str(), 0700) == 0, "permission restore failed");
        ::close(directory);
        require(result.phase == "Pending" && fs::exists(fixture.path / movie),
                "filesystem denial removed media or falsely reported completion");
    }
    RecordingCatalog catalog(fixture.path);
    const auto state = idle(catalog);
    require(state.pending_deletions == 0 && state.recovered_deletions == 1,
            "filesystem retry failed after permission restoration");
}
} // namespace

int main()
{
    try
    {
        guards_and_migration();
        active_leases();
        database_failure();
        crash_recovery();
        source_swap_and_retry();
        quarantine_budget_and_reader();
        filesystem_failure_retry();
        std::cout
            << "PASS: deletion guards, v1 migration, read/write leases, SQL faults, four crash "
               "boundaries, source swap restoration and quarantine quota/recovery\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
