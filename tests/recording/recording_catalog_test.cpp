#include "recording_catalog.hpp"
#include "recording_read.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <sqlite3.h>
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
using namespace std::chrono_literals;

void require(bool ok, const char* detail)
{
    if (!ok)
    {
        throw std::runtime_error(detail);
    }
}

struct Temporary
{
    fs::path path;

    Temporary()
    {
        char pattern[] = "/tmp/rk-recording-catalog-XXXXXX";
        const auto* result = ::mkdtemp(pattern);
        require(result != nullptr, "temporary directory unavailable");
        path = result;
    }

    ~Temporary()
    {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void write(const fs::path& path, const std::string& data = "test fixture")
{
    std::ofstream output(path);
    output << data;
    require(bool(output), "fixture write failed");
}

rkrobot::RecordingCatalogSnapshot idle(rkrobot::RecordingCatalog& catalog)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    for (;;)
    {
        const auto snapshot = catalog.snapshot();
        if (snapshot.phase != "Starting" && snapshot.pending == 0)
        {
            return snapshot;
        }
        require(std::chrono::steady_clock::now() < deadline, "catalog deadline exceeded");
        std::this_thread::sleep_for(5ms);
    }
}

void reconciliation()
{
    Temporary temporary;
    const auto& directory = temporary.path;
    const std::string first = "recording-first-1-1.mp4";
    const std::string second = "recording-second-1-1.mp4";
    write(directory / first);
    write(directory / second);
    write(directory / "recording-old-1-1.mp4.partial");
    write(directory / "recording-empty-1-1.mp4.partial", "");
    write(directory / "recording-orphan-1-1.mp4");
    write(directory / "unrelated.txt", "do not modify");
    fs::create_symlink("unrelated.txt", directory / "recording-link-1-1.mp4");
    {
        rkrobot::RecordingCatalog catalog(directory);
        auto state = idle(catalog);
        require(state.phase == "Ready", state.error.c_str());
        require(state.ready == 0 && state.orphan == 3 && state.partial == 2 && state.unsafe == 1,
                "startup inventory mismatch");
        require(!catalog.index_committed("../recording-outside.mp4"), "path traversal accepted");
        require(!catalog.index_committed(first + ".partial"), "partial accepted as ready");
        require(catalog.index_committed(first), "first indexing rejected");
        state = idle(catalog);
        require(state.ready == 1 && state.latest_artifact == first && state.orphan == 2,
                "committed identity not indexed");
        require(catalog.index_committed(first), "idempotent acknowledgement rejected");
        state = idle(catalog);
        require(state.ready == 1 && state.errors == 0, "duplicate entry created");
        require(catalog.index_committed(second), "second indexing rejected");
        state = idle(catalog);
        require(state.ready == 2 && state.latest_artifact == second, "latest ordering incorrect");
    }
    fs::remove(directory / first);
    write(directory / second, "changed contents with a different length");
    {
        rkrobot::RecordingCatalog catalog(directory);
        auto state = idle(catalog);
        require(state.ready == 0 && state.missing == 1 && state.changed == 1,
                "restart did not detect missing and changed identities");
        require(state.latest_artifact.empty(), "changed media exposed as ready");
        require(catalog.index_committed(second), "changed request not queued");
        state = idle(catalog);
        require(state.phase == "Error" && state.errors == 1 && state.recent.empty(),
                "changed indexed file silently overwritten");
        require(catalog.refresh(), "refresh rejected");
        state = idle(catalog);
        require(state.phase == "Ready" && state.missing == 1 && state.changed == 1,
                "refresh changed identity evidence");
        catalog.close();
        require(!catalog.refresh(), "closed worker accepted work");
    }
    require(fs::exists(directory / "recording-old-1-1.mp4.partial")
                && fs::exists(directory / "recording-orphan-1-1.mp4")
                && fs::is_symlink(directory / "recording-link-1-1.mp4"),
            "reconciliation deleted media or unrelated paths");
}

void database_failures()
{
    Temporary corrupt, linked, locked;
    write(corrupt.path / ".recordings.sqlite3", "not a sqlite database");
    ::chmod((corrupt.path / ".recordings.sqlite3").c_str(), 0600);
    {
        rkrobot::RecordingCatalog catalog(corrupt.path);
        require(idle(catalog).phase == "Error", "corrupt database accepted");
    }
    require(fs::file_size(corrupt.path / ".recordings.sqlite3") == 21, "corrupt database replaced");
    write(linked.path / "outside", "unchanged");
    fs::create_symlink("outside", linked.path / ".recordings.sqlite3");
    {
        rkrobot::RecordingCatalog catalog(linked.path);
        require(idle(catalog).phase == "Error", "database symlink followed");
    }
    require(fs::file_size(linked.path / "outside") == 9, "symlink target modified");
    rkrobot::RecordingCatalog catalog(locked.path);
    require(idle(catalog).phase == "Ready", "locked fixture initialization failed");
    write(locked.path / "recording-pressure-1-1.mp4");
    sqlite3* database = nullptr;
    require(sqlite3_open((locked.path / ".recordings.sqlite3").c_str(), &database) == SQLITE_OK,
            "lock fixture open failed");
    require(sqlite3_exec(database, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
            "exclusive lock fixture failed");
    unsigned rejected = 0;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < 128; ++i)
    {
        if (!catalog.index_committed("recording-pressure-1-1.mp4"))
        {
            ++rejected;
        }
    }
    require(std::chrono::steady_clock::now() - start < 100ms, "producer blocked on storage lock");
    require(rejected > 0
                && catalog.snapshot().pending <= rkrobot::RecordingCatalog::queue_limit + 1,
            "metadata queue is unbounded");
    sqlite3_exec(database, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(database);
    auto state = idle(catalog);
    require(catalog.refresh(), "post-lock refresh rejected");
    state = idle(catalog);
    require(state.phase == "Ready" && state.ready == 1 && state.dropped >= rejected,
            "worker did not recover after lock release");
}

void directory_and_schema_guards()
{
    Temporary temporary;
    const auto active = temporary.path / "active";
    fs::create_directory(active);
    ::chmod(active.c_str(), 0700);
    {
        rkrobot::RecordingCatalog catalog(active);
        require(idle(catalog).phase == "Ready", "directory fixture unavailable");
        fs::rename(active, temporary.path / "moved");
        fs::create_directory(active);
        ::chmod(active.c_str(), 0700);
        require(catalog.refresh(), "directory replacement check not queued");
        require(idle(catalog).phase == "Error", "replaced directory accepted");
        require(!fs::exists(active / ".recordings.sqlite3"), "replacement directory modified");
    }
    const auto schema_path = temporary.path / ".recordings.sqlite3";
    sqlite3* database = nullptr;
    require(sqlite3_open(schema_path.c_str(), &database) == SQLITE_OK,
            "future schema fixture failed");
    require(sqlite3_exec(database, "PRAGMA user_version=42", nullptr, nullptr, nullptr)
                == SQLITE_OK,
            "future schema fixture setup failed");
    sqlite3_close(database);
    ::chmod(schema_path.c_str(), 0600);
    {
        rkrobot::RecordingCatalog catalog(temporary.path);
        require(idle(catalog).phase == "Error", "unknown schema accepted");
    }
    require(sqlite3_open(schema_path.c_str(), &database) == SQLITE_OK,
            "future schema verification failed");
    sqlite3_stmt* version = nullptr;
    sqlite3_prepare_v2(database, "PRAGMA user_version", -1, &version, nullptr);
    require(sqlite3_step(version) == SQLITE_ROW && sqlite3_column_int(version, 0) == 42,
            "unknown schema overwritten");
    sqlite3_finalize(version);
    sqlite3_close(database);
}

void bounded_directory_scan()
{
    Temporary temporary;
    for (unsigned i = 0; i < rkrobot::RecordingCatalog::entry_limit + 2; ++i)
    {
        write(temporary.path / ("unrelated-" + std::to_string(i)), "");
    }
    rkrobot::RecordingCatalog catalog(temporary.path);
    const auto state = idle(catalog);
    require(state.phase == "Ready" && state.scan_truncated && state.ready == 0,
            "directory scan limit not reported");
    require(fs::exists(temporary.path / "unrelated-4097"), "scan deleted an unrelated file");
}

void directory_ownership()
{
    Temporary temporary;
    rkrobot::RecordingCatalog owner(temporary.path);
    require(idle(owner).phase == "Ready", "catalog owner unavailable");
    {
        rkrobot::RecordingCatalog competing(temporary.path);
        require(idle(competing).phase == "Error", "second catalog writer accepted");
    }
    owner.close();
    rkrobot::RecordingCatalog replacement(temporary.path);
    require(idle(replacement).phase == "Ready", "catalog lease was not released");
}

void recent_inventory()
{
    Temporary temporary;
    std::vector<std::string> names;
    {
        rkrobot::RecordingCatalog catalog(temporary.path);
        require(idle(catalog).recent.empty(), "new catalog was not empty");
        for (unsigned i = 0; i < 25; ++i)
        {
            const auto name =
                "recording-recent-" + std::string(i < 10 ? "0" : "") + std::to_string(i) + "-1.mp4";
            names.push_back(name);
            write(temporary.path / name);
            require(catalog.index_committed(name), "recent fixture not queued");
            require(idle(catalog).phase == "Ready", "recent fixture not indexed");
        }
    }
    // Force identical save times: filename DESC is the documented stable tie break.
    sqlite3* database = nullptr;
    require(sqlite3_open((temporary.path / ".recordings.sqlite3").c_str(), &database) == SQLITE_OK,
            "ordering database unavailable");
    require(sqlite3_exec(database, "UPDATE recordings SET saved_ms=1000", nullptr, nullptr, nullptr)
                == SQLITE_OK,
            "ordering fixture failed");
    sqlite3_close(database);
    fs::remove(temporary.path / names[24]);
    write(temporary.path / names[23], "different length from recorded identity");
    write(temporary.path / "recording-orphan-99.mp4");
    write(temporary.path / "recording-active-99.mp4.partial");
    {
        rkrobot::RecordingCatalog restarted(temporary.path);
        const auto state = idle(restarted);
        require(state.phase == "Ready" && state.ready == 23 && state.missing == 1
                    && state.changed == 1 && state.orphan == 1 && state.partial == 1,
                "recent view changed catalog accounting");
        require(state.recent.size() == rkrobot::RecordingCatalog::recent_limit,
                "recent view was not bounded");
        for (unsigned i = 0; i < state.recent.size(); ++i)
        {
            const auto& entry = state.recent[i];
            const std::string status = i == 0 ? "Missing" : i == 1 ? "Changed" : "Ready";
            require(entry.artifact == names[24 - i] && entry.status == status && entry.bytes == 12
                        && entry.saved_ms == 1000,
                    "recent order, identity status or recorded metadata mismatch");
        }
        require(state.latest_artifact == names[22], "latest valid entry not selected");
    }
}

rkrobot::RecordingOpenResult opened(const std::shared_ptr<rkrobot::RecordingOpenRequest>& request)
{
    require(bool(request), "open request was not accepted");
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    for (;;)
    {
        if (auto result = request->take())
        {
            return std::move(*result);
        }
        require(std::chrono::steady_clock::now() < deadline, "open request deadline exceeded");
        std::this_thread::sleep_for(5ms);
    }
}

void read_capabilities()
{
    Temporary temporary;
    const std::string name = "recording-read-1-1.mp4";
    const auto path = temporary.path / name;
    write(path, "original recording");
    write(temporary.path / "recording-orphan-1.mp4");
    rkrobot::RecordingCatalog catalog(temporary.path);
    require(idle(catalog).phase == "Ready", "read catalog unavailable");
    require(catalog.index_committed(name), "read fixture index rejected");
    require(idle(catalog).ready == 1, "read fixture not indexed");
    require(!catalog.open_committed("../recording-outside.mp4"), "read traversal accepted");
    require(!catalog.open_committed(name + ".partial"), "partial accepted for read");
    auto original = opened(catalog.open_committed(name));
    require(original.file && original.error.empty() && original.file->unchanged(),
            "valid recording read failed");
    const int fd = original.file->descriptor();
    require((::fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY && (::fcntl(fd, F_GETFD) & FD_CLOEXEC),
            "read capability flags invalid");
    require(!opened(catalog.open_committed("recording-orphan-1.mp4")).file,
            "unindexed file accepted for read");
    fs::rename(path, temporary.path / "held.mp4");
    write(path, "substituted inode");
    require(!opened(catalog.open_committed(name)).file, "replaced identity accepted for read");
    char data[18]{};
    require(::pread(fd, data, 18, 0) == 18 && std::string(data, 18) == "original recording",
            "pinned descriptor read the substituted path");
    write(temporary.path / "held.mp4", "in-place change");
    require(!original.file->unchanged(), "in-place file mutation was not detected");
    fs::remove(path);
    require(!opened(catalog.open_committed(name)).file, "missing file accepted for read");
    fs::create_symlink("held.mp4", path);
    require(!opened(catalog.open_committed(name)).file, "symlink accepted for read");
    auto cancelled = catalog.open_committed(name);
    require(bool(cancelled), "cancel fixture request rejected");
    cancelled->cancel();
    idle(catalog);
    require(!cancelled->take(), "cancelled request delivered a late result");
    original.file.reset();
}

void paged_inventory()
{
    Temporary temporary;
    std::vector<std::string> names;
    {
        rkrobot::RecordingCatalog writer(temporary.path);
        require(idle(writer).phase == "Ready", "paged fixture unavailable");
        for (unsigned i = 0; i < 45; ++i)
        {
            const auto name =
                "recording-page-" + std::string(i < 10 ? "0" : "") + std::to_string(i) + "-1.mp4";
            names.push_back(name);
            write(temporary.path / name);
            require(writer.index_committed(name), "paged fixture enqueue failed");
            require(idle(writer).phase == "Ready", "paged fixture indexing failed");
        }
    }
    sqlite3* database = nullptr;
    const auto database_path = temporary.path / ".recordings.sqlite3";
    require(sqlite3_open(database_path.c_str(), &database) == SQLITE_OK,
            "paged fixture database unavailable");
    require(sqlite3_exec(database, "UPDATE recordings SET saved_ms=1000", nullptr, nullptr, nullptr)
                == SQLITE_OK,
            "page tie fixture failed");
    sqlite3_close(database);
    rkrobot::RecordingCatalog catalog(temporary.path);
    auto state = idle(catalog);
    require(state.recent.size() == 20 && state.recent.front().artifact == names[44]
                && state.next_page_after == names[25] && state.page_number == 1,
            "first page boundary mismatch");
    require(!catalog.previous_page() && !catalog.first_page(), "first page underflow accepted");
    require(catalog.next_page(), "next page rejected");
    state = idle(catalog);
    require(state.page_number == 2 && state.page_after == names[25] && state.recent.size() == 20
                && state.recent.front().artifact == names[24]
                && state.recent.back().artifact == names[5] && state.next_page_after == names[5],
            "middle page duplicated or skipped rows");

    // A new newest item must not shift a historical page's keyset anchor.
    const std::string newest = "recording-added-1-1.mp4";
    write(temporary.path / newest);
    require(catalog.index_committed(newest), "new committed item not accepted while browsing");
    state = idle(catalog);
    require(state.ready == 46 && state.page_number == 2 && state.latest_artifact == newest
                && state.recent.front().artifact == names[24],
            "new recording shifted the historical page");
    fs::remove(temporary.path / names[25]); // Missing media is still an indexed anchor.
    fs::remove(temporary.path / names[20]);
    require(catalog.refresh(), "history refresh rejected");
    state = idle(catalog);
    require(state.page_number == 2 && state.missing == 2 && state.recent[4].status == "Missing",
            "history identity refresh failed");

    require(sqlite3_open(database_path.c_str(), &database) == SQLITE_OK,
            "paged lock fixture unavailable");
    require(sqlite3_exec(database, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
            "paged lock fixture failed");
    require(catalog.next_page(), "locked page request not queued");
    require(!catalog.next_page(), "busy navigation accepted a second page request");
    state = idle(catalog);
    require(state.phase == "Error" && state.worker_available && state.recent.empty()
                && state.page_number == 2,
            "failed query exposed stale rows or lost history");
    sqlite3_exec(database, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(database);
    require(catalog.refresh(), "unlock refresh rejected");
    state = idle(catalog);
    require(state.phase == "Ready" && state.page_number == 2
                && state.recent.front().artifact == names[24],
            "query retry lost page position");
    require(catalog.next_page(), "last page rejected");
    state = idle(catalog);
    require(state.page_number == 3 && state.recent.size() == 5
                && state.recent.front().artifact == names[4] && state.next_page_after.empty(),
            "last page boundary mismatch");
    const auto dropped = state.dropped;
    require(!catalog.next_page() && catalog.snapshot().dropped == dropped,
            "no-next action was treated as lost metadata");
    require(catalog.previous_page(), "previous page rejected");
    require(idle(catalog).page_number == 2, "previous page did not restore anchor");
    require(catalog.first_page(), "first page action rejected");
    state = idle(catalog);
    require(state.page_number == 1 && state.page_after.empty()
                && state.recent.front().artifact == newest,
            "first page did not reveal newest item");
}
} // namespace

int main()
{
    try
    {
        reconciliation();
        database_failures();
        directory_and_schema_guards();
        bounded_directory_scan();
        directory_ownership();
        recent_inventory();
        paged_inventory();
        read_capabilities();
        std::cout << "PASS: restart identity checks, orphan/partial preservation, DB faults, "
                     "bounded queue\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
