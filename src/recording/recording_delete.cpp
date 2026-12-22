#include "recording_delete.hpp"
#include "recording_artifact_name.hpp"
#include "recording_catalog.hpp"
#include <sqlite3.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <stdexcept>
#include <optional>

namespace rkrobot::detail
{
namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

struct Descriptor
{
    int value{-1};

    explicit Descriptor(int value)
        : value(value)
    {
    }

    ~Descriptor()
    {
        if (value >= 0)
        {
            ::close(value);
        }
    }

    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
};

struct Query
{
    sqlite3_stmt* value{};

    Query(sqlite3* database, const char* text, const std::string& name = {})
    {
        require(sqlite3_prepare_v2(database, text, -1, &value, nullptr) == SQLITE_OK,
                "delete_query");
        if (!name.empty()
            && sqlite3_bind_text(value, 1, name.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK)
        {
            sqlite3_finalize(value);
            throw std::runtime_error("delete_bind");
        }
    }

    ~Query()
    {
        sqlite3_finalize(value);
    }
};

void execute(sqlite3* database, const char* sql)
{
    require(sqlite3_exec(database, sql, nullptr, nullptr, nullptr) == SQLITE_OK, "delete_sql");
}

struct Transaction
{
    sqlite3* database;
    bool committed{false};

    explicit Transaction(sqlite3* db)
        : database(db)
    {
        execute(db, "BEGIN IMMEDIATE");
    }

    ~Transaction()
    {
        if (!committed)
        {
            sqlite3_exec(database, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    void commit()
    {
        execute(database, "COMMIT");
        committed = true;
    }
};

struct Identity
{
    sqlite3_int64 device{}, inode{}, size{}, seconds{}, nanos{};

    bool matches(const struct stat& status) const
    {
        return S_ISREG(status.st_mode) && status.st_uid == ::geteuid() && status.st_nlink == 1
               && device == sqlite3_int64(status.st_dev) && inode == sqlite3_int64(status.st_ino)
               && size == status.st_size && seconds == status.st_mtim.tv_sec
               && nanos == status.st_mtim.tv_nsec;
    }
};

std::optional<Identity> expected(sqlite3* database, const std::string& name)
{
    Query query(database, "SELECT dev,ino,size,sec,nsec FROM recordings WHERE name=?1", name);
    const int result = sqlite3_step(query.value);
    if (result == SQLITE_DONE)
    {
        return {};
    }
    require(result == SQLITE_ROW, "delete_lookup");
    return Identity{sqlite3_column_int64(query.value, 0),
                    sqlite3_column_int64(query.value, 1),
                    sqlite3_column_int64(query.value, 2),
                    sqlite3_column_int64(query.value, 3),
                    sqlite3_column_int64(query.value, 4)};
}

bool writer_lease(int fd)
{
    struct stat status
    {
    };

    require(fd >= 0 && ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode)
                && status.st_uid == ::geteuid() && status.st_nlink == 1
                && (status.st_mode & 077) == 0,
            "delete_writer_unavailable");
    return ::flock(fd, LOCK_EX | LOCK_NB) == 0;
}

int writer_open(int directory)
{
    return ::openat(directory,
                    ".recording-writer.lock",
                    O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC,
                    0600);
}

bool rename_new(int directory, const std::string& source, const std::string& target)
{
    return ::syscall(SYS_renameat2,
                     directory,
                     source.c_str(),
                     directory,
                     target.c_str(),
                     RENAME_NOREPLACE)
           == 0;
}

void remove_index(sqlite3* database, const std::string& name)
{
    Transaction transaction(database);
    for (const auto* sql :
         {"DELETE FROM recordings WHERE name=?1", "DELETE FROM recording_deletions WHERE name=?1"})
    {
        Query remove(database, sql, name);
        require(sqlite3_step(remove.value) == SQLITE_DONE, "delete_cleanup");
    }
    transaction.commit();
}
} // namespace

RecordingDeletion::RecordingDeletion(int directory, sqlite3* database, Hook hook)
    : directory_(directory),
      database_(database),
      hook_(std::move(hook))
{
}

void RecordingDeletion::checkpoint(RecordingDeleteStep step)
{
    if (hook_)
    {
        hook_(step);
    }
}

std::set<std::string> RecordingDeletion::pending() const
{
    Query query(database_, "SELECT name FROM recording_deletions ORDER BY name LIMIT 4097");
    std::set<std::string> names;
    int code{};
    while ((code = sqlite3_step(query.value)) == SQLITE_ROW)
    {
        const auto* text = sqlite3_column_text(query.value, 0);
        require(text, "delete_invalid_intent");
        const std::string name(reinterpret_cast<const char*>(text));
        require(is_recording_artifact(name), "delete_invalid_intent");
        names.insert(name);
        require(names.size() <= RecordingCatalog::entry_limit, "delete_intent_limit");
    }
    require(code == SQLITE_DONE, "delete_intent_query");
    return names;
}

RecordingDeleteResult RecordingDeletion::erase(const std::string& name)
{
    if (!is_recording_artifact(name))
    {
        return {"Rejected", "invalid_name"};
    }
    Descriptor writer(writer_open(directory_));
    if (!writer_lease(writer.value))
    {
        return {"Rejected", "writer_busy"};
    }
    bool durable = false;
    try
    {
        if (pending().count(name))
        {
            durable = true;
            return resume(name);
        }
        const auto identity = expected(database_, name);
        if (!identity)
        {
            return {"Rejected", "not_indexed"};
        }
        {
            Descriptor file(
                ::openat(directory_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
            if (file.value < 0)
            {
                return {"Rejected", "missing_or_unsafe"};
            }

            struct stat actual
            {
            };

            if (::fstat(file.value, &actual) != 0 || !identity->matches(actual))
            {
                return {"Rejected", "identity_changed"};
            }
            if (::flock(file.value, LOCK_EX | LOCK_NB) != 0)
            {
                return {"Rejected", "reader_busy"};
            }
            Query protection(database_, "SELECT 1 FROM protected_recordings WHERE name=?1", name);
            const int status = sqlite3_step(protection.value);
            if (status == SQLITE_ROW)
                return {"Rejected", "protected"};
            require(status == SQLITE_DONE, "delete_protection_query");
            const auto marker = recording_delete_marker(name);

            struct stat hidden
            {
            };

            if (::fstatat(directory_, marker.c_str(), &hidden, AT_SYMLINK_NOFOLLOW) == 0
                || errno != ENOENT)
            {
                return {"Rejected", "marker_exists"};
            }
            Transaction transaction(database_);
            Query insert(database_, "INSERT INTO recording_deletions VALUES(?1)", name);
            require(sqlite3_step(insert.value) == SQLITE_DONE, "delete_intent_write");
            transaction.commit();
            durable = true;
        }
        checkpoint(RecordingDeleteStep::IntentCommitted);
        return resume(name);
    }
    catch (const std::exception&)
    {
        // The caller reconciles the journal before reporting completion. Never
        // claim success when persistence or filesystem operations are uncertain.
        return {durable ? "Pending" : "Rejected", "storage_failure"};
    }
}

RecordingDeleteResult RecordingDeletion::resume(const std::string& name)
{
    const auto identity = expected(database_, name);
    if (!identity)
    {
        return {"Pending", "index_missing"};
    }
    const auto marker = recording_delete_marker(name);

    struct stat hidden
    {
    };

    bool quarantined = ::fstatat(directory_, marker.c_str(), &hidden, AT_SYMLINK_NOFOLLOW) == 0;
    if (!quarantined && errno != ENOENT)
    {
        return {"Pending", "marker_unavailable"};
    }
    Descriptor file(::openat(directory_,
                             (quarantined ? marker : name).c_str(),
                             O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (file.value < 0)
    {
        if (!quarantined && errno == ENOENT)
        {
            require(::fsync(directory_) == 0, "delete_directory_sync");
            remove_index(database_, name);
            return {"Completed", {}};
        }
        return {"Pending", "file_unavailable"};
    }

    struct stat actual
    {
    };

    if (::fstat(file.value, &actual) != 0 || !identity->matches(actual))
    {
        return {"Pending", "identity_changed"};
    }
    if (::flock(file.value, LOCK_EX | LOCK_NB) != 0)
    {
        return {"Pending", "reader_busy"};
    }
    if (!quarantined)
    {
        checkpoint(RecordingDeleteStep::SourceVerified);
        if (!rename_new(directory_, name, marker))
        {
            return {"Pending", "rename_failed"};
        }
        require(::fsync(directory_) == 0, "delete_quarantine_sync");
        checkpoint(RecordingDeleteStep::Quarantined);
    }
    // Verify the name captured by rename, not just the pre-rename descriptor.
    // If a different source was captured, restore it without overwriting anything.
    if (::fstatat(directory_, marker.c_str(), &hidden, AT_SYMLINK_NOFOLLOW) != 0
        || !identity->matches(hidden))
    {
        if (rename_new(directory_, marker, name))
        {
            ::fsync(directory_);
        }
        return {"Pending", "quarantine_identity_changed"};
    }
    require(::unlinkat(directory_, marker.c_str(), 0) == 0, "delete_unlink");
    require(::fsync(directory_) == 0, "delete_unlink_sync");
    checkpoint(RecordingDeleteStep::Unlinked);
    remove_index(database_, name);
    return {"Completed", {}};
}

RecordingDeleteRecovery RecordingDeletion::recover()
{
    RecordingDeleteRecovery result;
    result.pending = pending();
    if (result.pending.empty())
    {
        return result;
    }
    Descriptor writer(writer_open(directory_));
    if (!writer_lease(writer.value))
    {
        return result;
    }
    const auto names = result.pending;
    for (const auto& name : names)
    {
        try
        {
            if (resume(name).phase == "Completed")
            {
                result.pending.erase(name);
                result.completed.push_back(name);
            }
        }
        catch (const std::exception&)
        { /* Keep the confirmed intent for a later retry. */
        }
    }
    return result;
}
} // namespace rkrobot::detail
