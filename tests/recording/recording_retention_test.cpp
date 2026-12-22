#include "recording_catalog_store.hpp"
#include "recording_read.hpp"
#include <sqlite3.h>
#include <sys/stat.h>
#include <sys/file.h>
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
using namespace rkrobot;
namespace fs = std::filesystem;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

void idle(RecordingCatalog& catalog)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (catalog.snapshot().phase == "Starting" || catalog.snapshot().pending)
    {
        require(std::chrono::steady_clock::now() < end, "catalog deadline");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

struct Fixture
{
    fs::path path;
    std::unique_ptr<RecordingCatalog> catalog;

    Fixture()
    {
        char pattern[] = "/tmp/rk-retention-XXXXXX";
        auto* result = ::mkdtemp(pattern);
        require(result, "fixture creation");
        path = result;
        catalog = std::make_unique<RecordingCatalog>(path);
        idle(*catalog);
    }

    ~Fixture()
    {
        catalog.reset();
        fs::remove_all(path);
    }

    std::string seed(unsigned number, std::size_t bytes = 128)
    {
        const auto name = "recording-retention-1-" + std::to_string(number) + ".mp4";
        std::ofstream file(path / name);
        file << std::string(bytes, 'a');
        file.close();
        require(catalog->index_committed(name), "index rejection");
        idle(*catalog);
        return name;
    }
};

RecordingRetentionPolicy policy()
{
    RecordingRetentionPolicy result;
    result.enabled = true;
    result.keep_files = 2;
    result.max_age_seconds = 0;
    result.storage = {1024, 16384, 0};
    return result;
}

void persistent_protection()
{
    Fixture f;
    const auto a = f.seed(1), b = f.seed(2), c = f.seed(3);
    f.catalog.reset();
    {
        detail::CatalogStore store(f.path);
        store.set_protected(a, true);
        store.set_protected(c, true);
    }
    detail::CatalogStore store(f.path);
    auto result = store.maintain(policy(), false, {});
    require(result.passed && result.removed == std::vector<std::string>{b}, "protected oldest");
    result = store.maintain(policy(), true, {});
    require(!result.passed && result.reason == "retention_no_space" && result.removed.empty(),
            "protected capacity");
    require(store.erase(a).reason == "protected", "protected delete");
    store.set_protected(a, false);
    require(store.maintain(policy(), true, {}).passed && !fs::exists(f.path / a)
                && fs::exists(f.path / c), "unlock and retry");
}

void count_and_readers()
{
    Fixture f;
    auto a = f.seed(1), b = f.seed(2), c = f.seed(3);
    auto rule = policy();
    rule.enabled = false;
    require(f.catalog->maintain(rule, true).passed && fs::exists(f.path / a), "default purge");
    rule.enabled = true;
    auto request = f.catalog->open_committed(a);
    idle(*f.catalog);
    auto lease = request->take();
    require(lease && lease->file, "reader lease");
    auto denied = f.catalog->maintain(rule, false);
    require(!denied.passed && denied.reason == "retention_reader_busy" && fs::exists(f.path / b)
                && fs::exists(f.path / c),
            "pinned oldest skipped");
    lease.reset();
    auto done = f.catalog->maintain(rule, false);
    require(done.passed && done.removed.size() == 1 && done.removed[0] == a, "oldest count");
    auto next = f.catalog->maintain(rule, true);
    require(next.passed && next.removed.size() == 1 && next.removed[0] == b, "next slot");
    idle(*f.catalog);
    require(f.catalog->snapshot().ready == 1 && fs::exists(f.path / c), "ready count");
}

void quota_age_and_unknown()
{
    Fixture f;
    const auto a = f.seed(1, 1500), b = f.seed(2, 1500);
    auto rule = policy();
    rule.keep_files = 20;
    rule.storage.directory_bytes = 3500;
    auto done = f.catalog->maintain(rule, true);
    require(done.passed && done.removed.size() == 1 && done.removed[0] == a, "quota oldest");
    f.catalog.reset();
    sqlite3* db = nullptr;
    require(sqlite3_open((f.path / ".recordings.sqlite3").c_str(), &db) == SQLITE_OK,
            "age database");
    require(sqlite3_exec(db, "UPDATE recordings SET saved_ms=1", nullptr, nullptr, nullptr)
                == SQLITE_OK,
            "age timestamp");
    sqlite3_close(db);
    f.catalog = std::make_unique<RecordingCatalog>(f.path);
    idle(*f.catalog);
    rule.max_age_seconds = 1;
    require(f.catalog->maintain(rule, false).passed && !fs::exists(f.path / b), "age expiry");
    std::ofstream(f.path / "unrelated.txt") << "untouched";
    const auto orphan = f.path / "recording-orphan-1-1.mp4";
    std::ofstream(orphan) << std::string(3500, 'u');
    const auto partial = f.path / "recording-orphan-2-1.mp4.partial";
    std::ofstream(partial) << "incomplete";
    auto no_space = f.catalog->maintain(rule, true);
    require(!no_space.passed && no_space.reason == "retention_no_space" && fs::exists(orphan)
                && fs::exists(partial) && fs::exists(f.path / "unrelated.txt"),
            "unknown data purged");
}

void failures_and_recovery()
{
    Fixture f;
    const auto a = f.seed(1), b = f.seed(2), c = f.seed(3);
    auto rule = policy();
    const int writer = ::open((f.path / ".recording-writer.lock").c_str(), O_RDWR | O_CREAT, 0600);
    require(writer >= 0 && ::flock(writer, LOCK_EX | LOCK_NB) == 0, "writer lease");
    auto busy = f.catalog->maintain(rule, false);
    require(!busy.passed && busy.reason == "retention_writer_busy", "writer deleted");
    ::close(writer);
    fs::rename(f.path / a, f.path / "held");
    std::ofstream(f.path / a) << "replacement";
    auto changed = f.catalog->maintain(rule, false);
    require(!changed.passed && changed.reason == "retention_inventory" && fs::exists(f.path / b),
            "identity ignored");
    fs::remove(f.path / a);
    fs::rename(f.path / "held", f.path / a);
    ::chmod(f.path.c_str(), 0500);
    auto denied = f.catalog->maintain(rule, false);
    require(!denied.passed && fs::exists(f.path / a), "readonly directory erased");
    ::chmod(f.path.c_str(), 0700);
    require(f.catalog->maintain(rule, false).passed && !fs::exists(f.path / a), "retry recovery");
    auto invalid = rule;
    invalid.keep_files = 1;
    bool rejected = false;
    try
    {
        f.catalog->maintain(invalid, false);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    require(rejected && fs::exists(f.path / c), "invalid policy");
}
} // namespace

int main()
{
    try
    {
        persistent_protection();
        count_and_readers();
        quota_age_and_unknown();
        failures_and_recovery();
        std::cout
            << "PASS retention: count/age/quota/unknown/reader/writer/identity/permission/retry\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
