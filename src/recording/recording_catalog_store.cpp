#include "store_compat.hpp"
#include "recording_catalog_store.hpp"
#include "recording_artifact_name.hpp"
#include <sqlite3.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
namespace
{
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        throw std::runtime_error(detail);
    }
}

bool artifact_name(const std::string& name)
{
    return is_recording_artifact(name);
}

struct Directory
{
    int fd{-1};
    std::string canonical;

    explicit Directory(const std::string& path)
    {
        require(std::filesystem::path(path).is_absolute(), "Catalog directory must be absolute");
        const bool created = std::filesystem::create_directories(path);
        fd = ::open(path.c_str(), O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        require(fd >= 0, "Catalog directory unavailable");

        struct stat status
        {
        };

        const bool valid = (!created || ::fchmod(fd, 0700) == 0) && ::fstat(fd, &status) == 0
                           && status.st_uid == ::geteuid() && (status.st_mode & 077) == 0;
        if (!valid)
        {
            ::close(fd);
            fd = -1;
            throw std::runtime_error("Catalog directory must be private and owned by this user");
        }
        try
        {
            canonical = std::filesystem::canonical(path).string();
            check();
        }
        catch (...)
        {
            ::close(fd);
            fd = -1;
            throw;
        }
    }

    void check() const
    {
        struct stat held
        {
        }, named{};

        require(::fstat(fd, &held) == 0 && ::lstat(canonical.c_str(), &named) == 0
                    && S_ISDIR(named.st_mode) && held.st_dev == named.st_dev
                    && held.st_ino == named.st_ino,
                "Catalog directory identity changed");
    }

    ~Directory()
    {
        if (fd >= 0)
        {
            ::close(fd);
        }
    }

    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
};

struct Statement
{
    sqlite3_stmt* value{};

    Statement(sqlite3* database, const char* sql)
    {
        require(sqlite3_prepare_v2(database, sql, -1, &value, nullptr) == SQLITE_OK,
                "Catalog query preparation failed");
    }

    ~Statement()
    {
        sqlite3_finalize(value);
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
};

struct CatalogLease
{
    int fd{-1};

    explicit CatalogLease(int directory)
    {
        fd = ::openat(
            directory, ".recordings.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        require(fd >= 0, "Catalog ownership file unavailable");

        struct stat status
        {
        };

        if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_nlink != 1
            || status.st_uid != ::geteuid() || (status.st_mode & 077) != 0
            || ::flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            ::close(fd);
            fd = -1;
            throw std::runtime_error("Catalog directory unavailable or owned by another instance");
        }
    }

    ~CatalogLease()
    {
        if (fd >= 0)
        {
            ::close(fd);
        }
    }

    CatalogLease(const CatalogLease&) = delete;
    CatalogLease& operator=(const CatalogLease&) = delete;
};

struct DirectoryScan
{
    DIR* value{};

    explicit DirectoryScan(int directory)
    {
        const int fd = ::dup(directory);
        require(fd >= 0, "Catalog scan descriptor unavailable");
        value = ::fdopendir(fd);
        if (!value)
        {
            ::close(fd);
            throw std::runtime_error("Catalog directory scan unavailable");
        }
        ::rewinddir(value);
    }

    ~DirectoryScan()
    {
        ::closedir(value);
    }

    DirectoryScan(const DirectoryScan&) = delete;
    DirectoryScan& operator=(const DirectoryScan&) = delete;
};

struct Identity
{
    sqlite3_int64 device{}, inode{}, size{}, seconds{}, nanoseconds{};

    bool operator==(const Identity& other) const
    {
        return device == other.device && inode == other.inode && size == other.size
               && seconds == other.seconds && nanoseconds == other.nanoseconds;
    }
};

bool file_identity(int directory,
                   const std::string& name,
                   Identity& result,
                   bool allow_empty = false)
{
    struct stat status
    {
    };

    if (::fstatat(directory, name.c_str(), &status, AT_SYMLINK_NOFOLLOW) != 0
        || !S_ISREG(status.st_mode) || status.st_uid != ::geteuid() || status.st_nlink != 1
        || status.st_size < 0 || (!allow_empty && status.st_size == 0)
        || status.st_ino > std::uint64_t(INT64_MAX))
    {
        return false;
    }
    result = {sqlite3_int64(status.st_dev),
              sqlite3_int64(status.st_ino),
              status.st_size,
              status.st_mtim.tv_sec,
              status.st_mtim.tv_nsec};
    return true;
}

class Store
{
    Directory directory_;
    CatalogLease lease_;
    sqlite3* database_{};

    void execute(const char* sql)
    {
        require(sqlite3_exec(database_, sql, nullptr, nullptr, nullptr) == SQLITE_OK,
                "Catalog transaction failed");
    }

    std::map<std::string, Identity> entries()
    {
        Statement query(database_,
                        "SELECT name,dev,ino,size,sec,nsec FROM recordings "
                        "ORDER BY saved_ms DESC,name DESC LIMIT 4097");
        std::map<std::string, Identity> result;
        int code = SQLITE_ROW;
        while ((code = sqlite3_step(query.value)) == SQLITE_ROW)
        {
            const auto* text = sqlite3_column_text(query.value, 0);
            require(text != nullptr, "Catalog contains an invalid entry");
            std::string name(reinterpret_cast<const char*>(text));
            require(artifact_name(name), "Catalog contains an invalid artifact name");
            Identity identity{sqlite3_column_int64(query.value, 1),
                              sqlite3_column_int64(query.value, 2),
                              sqlite3_column_int64(query.value, 3),
                              sqlite3_column_int64(query.value, 4),
                              sqlite3_column_int64(query.value, 5)};
            result.emplace(std::move(name), identity);
            require(result.size() <= RecordingCatalog::entry_limit, "Catalog entry limit exceeded");
        }
        require(code == SQLITE_DONE, "Catalog query failed");
        return result;
    }

  public:
    explicit Store(const std::string& path)
        : directory_(path),
          lease_(directory_.fd)
    {
        // Newer SQLite rejects /proc/self/fd links with OPEN_NOFOLLOW. Resolve the
        // real path and verify it against the held directory before each operation.
        const auto database_path = directory_.canonical + "/.recordings.sqlite3";
        const int file = ::openat(
            directory_.fd, ".recordings.sqlite3", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        require(file >= 0, "Catalog database unavailable");

        struct stat status
        {
        };

        const bool valid = ::fstat(file, &status) == 0 && S_ISREG(status.st_mode)
                           && status.st_nlink == 1 && status.st_uid == ::geteuid()
                           && (status.st_mode & 077) == 0;
        ::close(file);
        require(valid, "Catalog database identity invalid");
        const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW;
        if (sqlite3_open_v2(database_path.c_str(), &database_, flags, nullptr) != SQLITE_OK)
        {
            sqlite3_close(database_);
            database_ = nullptr;
            throw std::runtime_error("Catalog database open failed");
        }
        try
        {
            directory_.check();
            sqlite3_busy_timeout(database_, 50);
            int schema = 0;
            {
                Statement version(database_, "PRAGMA user_version");
                require(sqlite3_step(version.value) == SQLITE_ROW, "Catalog schema unavailable");
                schema = sqlite3_column_int(version.value, 0);
            }
            require(schema == 0 || schema == 1 || schema == 2 || schema == 3, "Unsupported catalog schema");
            if (schema == 0)
            {
                Statement empty(database_,
                                "SELECT count(*) FROM sqlite_master "
                                "WHERE name NOT LIKE 'sqlite_%'");
                require(sqlite3_step(empty.value) == SQLITE_ROW
                            && sqlite3_column_int64(empty.value, 0) == 0,
                        "Unrecognized catalog database");
            }
            execute(
                "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL; PRAGMA trusted_schema=OFF;");
            if (schema == 0)
            {
                execute("BEGIN IMMEDIATE; CREATE TABLE recordings("
                        "name TEXT PRIMARY KEY,dev INTEGER NOT NULL,ino INTEGER NOT NULL,"
                        "size INTEGER NOT NULL,sec INTEGER NOT NULL,nsec INTEGER NOT NULL,"
                        "saved_ms INTEGER NOT NULL); PRAGMA user_version=1; COMMIT;");
            }
            if (schema < 2)
            {
                execute("BEGIN IMMEDIATE; CREATE TABLE recording_deletions("
                        "name TEXT PRIMARY KEY); PRAGMA user_version=2; COMMIT;");
            }
            if (schema < 3)
            {
                execute("BEGIN IMMEDIATE; CREATE TABLE IF NOT EXISTS protected_recordings("
                        "name TEXT PRIMARY KEY); PRAGMA user_version=3; COMMIT;");
            }
            prepareStoreExtension(database_, false);
        }
        catch (...)
        {
            sqlite3_close(database_);
            database_ = nullptr;
            throw;
        }
    }

    ~Store()
    {
        sqlite3_close(database_);
    }

    void index(const std::string& name)
    {
        directory_.check();
        require(artifact_name(name), "Invalid committed recording name");
        Identity identity;
        require(file_identity(directory_.fd, name, identity),
                "Committed recording identity invalid");
        const auto known = entries();
        const auto found = known.find(name);
        if (found != known.end())
        {
            require(found->second == identity, "Indexed recording identity changed");
            return; // Idempotent acknowledgement, never overwrite another identity.
        }
        require(known.size() < RecordingCatalog::entry_limit, "Catalog capacity reached");
        Statement insert(database_, "INSERT INTO recordings VALUES(?1,?2,?3,?4,?5,?6,?7)");
        require(sqlite3_bind_text(insert.value, 1, name.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK,
                "Catalog name binding failed");
        const sqlite3_int64 values[] = {identity.device,
                                        identity.inode,
                                        identity.size,
                                        identity.seconds,
                                        identity.nanoseconds,
                                        std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::system_clock::now().time_since_epoch())
                                            .count()};
        for (int i = 0; i < 6; ++i)
        {
            require(sqlite3_bind_int64(insert.value, i + 2, values[i]) == SQLITE_OK,
                    "Catalog identity binding failed");
        }
        require(sqlite3_step(insert.value) == SQLITE_DONE, "Catalog insertion failed");
    }

    std::shared_ptr<RecordingFile> open(const std::string& name)
    {
        directory_.check();
        require(artifact_name(name), "Invalid recording name");
        require(!detail::RecordingDeletion(directory_.fd, database_).pending().count(name),
                "Recording has a confirmed deletion pending");
        const auto known = entries();
        const auto found = known.find(name);
        require(found != known.end(), "Recording is not indexed");
        const int fd =
            ::openat(directory_.fd, name.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        require(fd >= 0, "Recording is missing or cannot be opened");
        try
        {
            struct stat actual
            {
            };

            require(::fstat(fd, &actual) == 0 && S_ISREG(actual.st_mode)
                        && actual.st_uid == ::geteuid() && actual.st_nlink == 1
                        && actual.st_size > 0,
                    "Recording file is unsafe");
            const Identity identity{sqlite3_int64(actual.st_dev),
                                    sqlite3_int64(actual.st_ino),
                                    actual.st_size,
                                    actual.st_mtim.tv_sec,
                                    actual.st_mtim.tv_nsec};
            require(identity == found->second, "Recording file identity changed");
            require(::flock(fd, LOCK_SH | LOCK_NB) == 0, "Recording is being deleted");
            directory_.check();
            return std::make_shared<RecordingFile>(fd, name, actual);
        }
        catch (...)
        {
            ::close(fd);
            throw;
        }
    }

    void set_protected(const std::string& name, bool protect)
    {
        auto lease = open(name);
        Statement change(database_, protect
            ? "INSERT OR IGNORE INTO protected_recordings SELECT ?1 WHERE NOT EXISTS "
              "(SELECT 1 FROM recording_deletions WHERE name=?1)"
            : "DELETE FROM protected_recordings WHERE name=?1");
        require(sqlite3_bind_text(change.value, 1, name.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK,
                "protection_bind");
        require(sqlite3_step(change.value) == SQLITE_DONE, "protection_update");
        if (protect)
        {
            Statement check(database_, "SELECT 1 FROM protected_recordings WHERE name=?1");
            require(sqlite3_bind_text(check.value, 1, name.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK
                        && sqlite3_step(check.value) == SQLITE_ROW, "protection_not_applied");
        }
    }

    detail::RecordingDeleteResult erase(const std::string& name)
    {
        directory_.check();
        auto result = detail::RecordingDeletion(directory_.fd, database_).erase(name);
        directory_.check();
        return result;
    }

    RecordingRetentionResult maintain(const RecordingRetentionPolicy& policy,
                                      bool reserve_next,
                                      const std::string& committed)
    {
        validate_recording_retention(policy);
        if (!committed.empty())
        {
            index(committed);
        }
        RecordingRetentionResult result;
        if (!policy.enabled)
        {
            result.passed = true;
            return result;
        }
        directory_.check();
        // Refuse ambiguous inventory; unknown files are never adopted or purged.
        auto view = reconcile({});
        if (view.missing || view.changed || view.unsafe || view.scan_truncated
            || view.pending_deletions)
        {
            result.reason = "retention_inventory";
            return result;
        }
        std::vector<std::pair<std::string, std::int64_t>> oldest;
        {
            Statement query(database_,
                            "SELECT name,saved_ms FROM recordings ORDER BY saved_ms ASC,name ASC");
            int code;
            while ((code = sqlite3_step(query.value)) == SQLITE_ROW)
            {
                require(oldest.size() < RecordingCatalog::entry_limit, "retention_entry_limit");
                oldest.emplace_back(
                    reinterpret_cast<const char*>(sqlite3_column_text(query.value, 0)),
                    sqlite3_column_int64(query.value, 1));
            }
            require(code == SQLITE_DONE, "retention_query");
        }
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        auto needs_room = [&]
        {
            const auto bytes = recording_managed_bytes(directory_.fd);
            const auto next = reserve_next ? policy.storage.file_bytes : 0;
            if (policy.storage.directory_bytes
                && (bytes > policy.storage.directory_bytes
                    || next > policy.storage.directory_bytes - bytes))
            {
                return true;
            }
            struct statvfs space
            {
            };
            require(::fstatvfs(directory_.fd, &space) == 0 && space.f_frsize
                        && space.f_bavail <= UINT64_MAX / space.f_frsize,
                    "retention_space_query");
            const auto available = std::uint64_t(space.f_bavail) * space.f_frsize;
            return policy.storage.reserve_bytes > available
                   || next > available - policy.storage.reserve_bytes;
        };
        std::size_t position = 0;
        for (;;)
        {
            const bool count =
                oldest.size() - result.removed.size() + (reserve_next ? 1 : 0) > policy.keep_files;
            const bool age =
                position < oldest.size() && policy.max_age_seconds && oldest[position].second <= now
                && std::uint64_t(now - oldest[position].second) > policy.max_age_seconds * 1000;
            if (!count && !age && !needs_room())
            {
                result.passed = true;
                return result;
            }
            if (position == oldest.size())
            {
                result.reason = "retention_no_space";
                return result;
            }
            const auto removed = erase(oldest[position].first);
            if (removed.reason == "protected")
            {
                ++position;
                continue;
            }
            if (removed.phase != "Completed")
            {
                result.reason = "retention_" + removed.reason;
                return result; // Never skip a pinned oldest file and erase newer ones instead.
            }
            result.removed.push_back(oldest[position++].first);
        }
    }

    RecordingCatalogSnapshot reconcile(const std::string& requested_after)
    {
        directory_.check();
        RecordingCatalogSnapshot result;
        result.phase = "Ready";
        auto recovery = detail::RecordingDeletion(directory_.fd, database_).recover();
        result.pending_deletions = recovery.pending.size();
        result.recovered_delete_artifacts = std::move(recovery.completed);
        result.page_reset = !result.recovered_delete_artifacts.empty();
        const std::string after = result.page_reset ? std::string{} : requested_after;
        const auto known = entries();
        require(after.empty() || (artifact_name(after) && known.count(after)),
                "Catalog page anchor is no longer indexed; return to first page");
        result.page_after = after;
        bool visible = after.empty();
        // Iterate in save order, with a stable tie break. Counts still cover the
        // whole bounded catalog; the GUI only receives one page of twenty rows.
        Statement latest(database_,
                         "SELECT name,saved_ms FROM recordings ORDER BY saved_ms DESC,name DESC");
        int code = SQLITE_ROW;
        while ((code = sqlite3_step(latest.value)) == SQLITE_ROW)
        {
            const std::string name(
                reinterpret_cast<const char*>(sqlite3_column_text(latest.value, 0)));
            if (recovery.pending.count(name))
            {
                if (name == after)
                {
                    visible = true;
                }
                continue;
            }
            Identity actual;
            const auto& expected = known.at(name);
            std::string status = "Changed";

            struct stat named
            {
            };

            if (::fstatat(directory_.fd, name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
            {
                require(errno == ENOENT, "Indexed recording cannot be inspected");
                status = "Missing";
                ++result.missing;
            }
            else if (file_identity(directory_.fd, name, actual) && actual == expected)
            {
                status = "Ready";
                ++result.ready;
            }
            if (status == "Changed")
            {
                ++result.changed;
            }
            if (status == "Ready" && result.latest_artifact.empty())
            {
                result.latest_artifact = name;
            }
            // The immutable indexed name anchors this page in save order. New
            // recordings inserted before it do not shift an older page's start.
            if (!visible)
            {
                visible = name == after;
                continue;
            }
            if (result.recent.size() < RecordingCatalog::recent_limit)
            {
                require(expected.size > 0, "Invalid indexed recording size");
                result.recent.push_back({name,
                                         status,
                                         static_cast<std::uint64_t>(expected.size),
                                         sqlite3_column_int64(latest.value, 1)});
            }
            else if (result.next_page_after.empty())
            {
                result.next_page_after = result.recent.back().artifact;
            }
        }
        require(code == SQLITE_DONE, "Catalog recent query failed");

        DirectoryScan scan(directory_.fd);
        unsigned inspected = 0;
        errno = 0;
        while (auto* entry = ::readdir(scan.value))
        {
            const std::string name = entry->d_name;
            if (name == "." || name == "..")
            {
                continue;
            }
            if (++inspected > RecordingCatalog::entry_limit)
            {
                result.scan_truncated = true;
                break;
            }
            const bool partial = name.size() > 8
                                 && name.compare(name.size() - 8, 8, ".partial") == 0
                                 && artifact_name(name.substr(0, name.size() - 8));
            if (is_recording_delete_marker(name))
            {
                if (!recovery.pending.count(name.substr(8, name.size() - 16)))
                {
                    ++result.unsafe;
                }
                continue;
            }
            if (!partial && (!artifact_name(name) || known.count(name)))
            {
                continue;
            }
            Identity identity;
            if (!file_identity(directory_.fd, name, identity, partial))
            {
                ++result.unsafe;
            }
            else if (partial)
            {
                ++result.partial;
            }
            else
            {
                ++result.orphan;
            }
            errno = 0;
        }
        const int error = errno;
        require(error == 0, "Catalog directory scan failed");
        return result;
    }
};
} // namespace

namespace detail
{
bool valid_artifact_name(const std::string& name)
{
    return artifact_name(name);
}

struct CatalogStore::Impl
{
    Store store;

    explicit Impl(const std::string& directory)
        : store(directory)
    {
    }
};

CatalogStore::CatalogStore(const std::string& directory)
    : impl_(std::make_unique<Impl>(directory))
{
}

CatalogStore::~CatalogStore() = default;

std::shared_ptr<RecordingFile> CatalogStore::open(const std::string& artifact)
{
    return impl_->store.open(artifact);
}

RecordingDeleteResult CatalogStore::erase(const std::string& artifact)
{
    return impl_->store.erase(artifact);
}

void CatalogStore::set_protected(const std::string& name, bool protect)
{
    impl_->store.set_protected(name, protect);
}

void CatalogStore::index(const std::string& artifact)
{
    impl_->store.index(artifact);
}

RecordingRetentionResult CatalogStore::maintain(const RecordingRetentionPolicy& policy,
                                                bool reserve_next,
                                                const std::string& committed)
{
    return impl_->store.maintain(policy, reserve_next, committed);
}

RecordingCatalogSnapshot CatalogStore::reconcile(const std::string& after)
{
    return impl_->store.reconcile(after);
}
} // namespace detail
} // namespace rkrobot
