#include "event_clip_store.hpp"
#include "recording_artifact_name.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <sqlite3.h>
#include <gst/gst.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <array>
#include <cstring>
#include <stdexcept>

namespace rkrobot
{
namespace
{
void require(bool value, const char* reason)
{
    if (!value)
    {
        throw std::runtime_error(reason);
    }
}

class Query
{
  public:
    sqlite3_stmt* statement{};

    Query(sqlite3* database, const char* sql)
    {
        require(sqlite3_prepare_v2(database, sql, -1, &statement, nullptr) == SQLITE_OK,
                "event_index_query");
    }

    ~Query()
    {
        sqlite3_finalize(statement);
    }

    void text(int slot, const std::string& value)
    {
        require(sqlite3_bind_text(statement, slot, value.c_str(), -1, SQLITE_TRANSIENT)
                    == SQLITE_OK,
                "event_index_bind");
    }

    void number(int slot, std::int64_t value)
    {
        require(sqlite3_bind_int64(statement, slot, value) == SQLITE_OK, "event_index_bind");
    }

    std::string text(int column) const
    {
        const auto* value = sqlite3_column_text(statement, column);
        return value ? reinterpret_cast<const char*>(value) : "";
    }
};

int kind_mask(const std::string& kind)
{
    if (kind.empty())
    {
        return 0;
    }
    if (kind == "person")
    {
        return 1;
    }
    if (kind == "motion")
    {
        return 2;
    }
    if (kind == "manual")
    {
        return 4;
    }
    throw std::invalid_argument("Invalid event kind");
}

bool event_artifact(const std::string& name)
{
    return is_recording_artifact(name) && name.compare(0, 16, "recording-event-") == 0;
}

std::string hash_file(int fd)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    std::array<char, 65536> bytes;
    off_t position = 0;
    for (;;)
    {
        const auto count = pread(fd, bytes.data(), bytes.size(), position);
        require(count >= 0, "event_hash_read");
        if (!count)
        {
            break;
        }
        hash.addData(bytes.data(), int(count));
        position += count;
    }
    return hash.result().toHex().toStdString();
}
} // namespace

struct EventClipStore::Impl
{
    int directory{-1}, ownership{-1}, output{-1};
    std::unique_ptr<detail::CatalogStore> catalog;
    RecordingStoragePolicy policy;
    unsigned keep_files{};
    std::unique_ptr<RecordingStorageGuard> guard;
    EventStoreHook hook;
    std::string artifact, partial, marker;
    bool prepared{}, published{};
    unsigned recovered{};
    sqlite3* event_index{};

    ~Impl()
    {
        if (event_index)
        {
            sqlite3_close(event_index);
        }
        if (output >= 0)
        {
            close(output);
        }
        if (ownership >= 0)
        {
            close(ownership);
        }
        if (directory >= 0)
        {
            close(directory);
        }
    }

    void stage(const char* name)
    {
        if (hook)
        {
            hook(name);
        }
    }

    void prune_deleted_metadata()
    {
        std::vector<std::string> removed;
        {
            Query query(event_index, "SELECT artifact FROM event_clips "
                                     "WHERE NOT EXISTS (SELECT 1 FROM recordings WHERE name=artifact)");
            int status;
            while ((status = sqlite3_step(query.statement)) == SQLITE_ROW)
                removed.push_back(query.text(0));
            require(status == SQLITE_DONE, "event_prune_query");
        }
        for (const auto& name : removed)
        {
            require(event_artifact(name), "event_prune_name");
            struct stat info{};
            if (fstatat(directory, name.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0)
                continue;
            require(errno == ENOENT, "event_prune_lookup");
            const auto metadata = name + ".event.json";
            require(unlinkat(directory, metadata.c_str(), 0) == 0 || errno == ENOENT,
                    "event_prune_metadata");
            require(fsync(directory) == 0, "event_prune_sync");
            Query erase(event_index, "DELETE FROM event_clips WHERE artifact=?1");
            erase.text(1, name);
            require(sqlite3_step(erase.statement) == SQLITE_DONE, "event_prune_index");
        }
    }

    void index_event(const QJsonObject& metadata)
    {
        const auto events = metadata.value("events").toArray();
        require(!events.isEmpty() && events.size() <= 64, "event_metadata_events");
        int mask = 0;
        for (const auto& event : events)
        {
            mask |= kind_mask(event.toObject().value("kind").toString().toStdString());
        }
        const auto occurred =
            events.first().toObject().value("trigger_utc_ms").toString().toLongLong();
        require(occurred > 0 && mask != 0, "event_metadata_time");
        Query insert(event_index, "INSERT OR IGNORE INTO event_clips VALUES(?1,?2,?3,?4)");
        insert.text(1, metadata.value("artifact").toString().toStdString());
        insert.number(2, occurred);
        insert.number(3, mask);
        insert.text(4, QJsonDocument(metadata).toJson(QJsonDocument::Compact).toStdString());
        require(sqlite3_step(insert.statement) == SQLITE_DONE, "event_index_commit");
    }

    QJsonObject read_metadata(const std::string& name)
    {
        const int fd =
            openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        require(fd >= 0, "event_metadata_open");

        struct stat identity
        {
        };

        if (fstat(fd, &identity) != 0 || !S_ISREG(identity.st_mode) || identity.st_uid != geteuid()
            || identity.st_size > 32768)
        {
            close(fd);
            throw std::runtime_error("event_metadata_identity");
        }
        QFile file;
        if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        {
            close(fd);
            throw std::runtime_error("event_metadata_read");
        }
        const auto bytes = file.read(32769);
        require(bytes.size() <= 32768, "event_metadata_limit");
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(bytes, &error);
        require(error.error == QJsonParseError::NoError && doc.isObject(), "event_metadata_parse");
        return doc.object();
    }

    void verify(const std::string& name, const QJsonObject& metadata)
    {
        const int fd =
            openat(directory, name.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        require(fd >= 0, "event_recovery_file_missing");
        QFile holder;
        if (!holder.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        {
            close(fd);
            throw std::runtime_error("event_recovery_file_handle");
        }

        struct stat stat
        {
        };

        const bool matches =
            fstat(fd, &stat) == 0 && S_ISREG(stat.st_mode) && stat.st_uid == geteuid()
            && stat.st_nlink <= 2
            && QString::number(stat.st_size) == metadata.value("bytes").toString()
            && QString::fromStdString(hash_file(fd)) == metadata.value("sha256").toString();
        require(matches, "event_recovery_identity_or_hash");
    }

    void write_metadata(QJsonObject metadata)
    {
        metadata["artifact"] = QString::fromStdString(artifact);

        struct stat stat
        {
        };

        require(fstat(output, &stat) == 0 && stat.st_size > 0, "event_empty_file");
        metadata["bytes"] = QString::number(stat.st_size);
        metadata["sha256"] = QString::fromStdString(hash_file(output));
        metadata["saved_utc_ms"] = QString::number(QDateTime::currentMSecsSinceEpoch());
        const auto bytes = QJsonDocument(metadata).toJson(QJsonDocument::Compact);
        require(bytes.size() <= 32768, "event_metadata_limit");
        const int fd = openat(
            directory, marker.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        require(fd >= 0, "event_prepare_open");
        const bool complete =
            write(fd, bytes.constData(), bytes.size()) == bytes.size() && fsync(fd) == 0;
        close(fd);
        require(complete && fsync(directory) == 0, "event_prepare_sync");
    }

    void recover()
    {
        const int copy = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);

        struct CloseDirectory
        {
            void operator()(DIR* value) const
            {
                closedir(value);
            }
        };

        std::unique_ptr<DIR, CloseDirectory> scan(fdopendir(copy));
        if (!scan)
        {
            close(copy);
            throw std::runtime_error("event_recovery_scan");
        }
        std::vector<std::string> markers, completed, partials;
        while (auto* entry = readdir(scan.get()))
        {
            const std::string name = entry->d_name;
            if (name.size() > 8 && name.compare(0, 7, ".event-") == 0
                && name.compare(name.size() - 8, 8, ".pending") == 0)
            {
                markers.push_back(name);
            }
            else if (name.size() > 11 && name.compare(name.size() - 11, 11, ".event.json") == 0)
            {
                completed.push_back(name);
            }
            else if (is_recording_partial(name) && name.compare(0, 16, "recording-event-") == 0)
            {
                partials.push_back(name);
            }
            require(markers.size() + completed.size() + partials.size() <= 4096,
                    "event_recovery_limit");
        }
        for (const auto& name : markers)
        {
            auto metadata = read_metadata(name);
            const auto target = metadata.value("artifact").toString().toStdString();
            require(event_artifact(target) && name == ".event-" + target + ".pending",
                    "event_recovery_name");
            const auto temp = target + ".partial";

            struct stat stat
            {
            };

            if (fstatat(directory, target.c_str(), &stat, AT_SYMLINK_NOFOLLOW) != 0)
            {
                require(errno == ENOENT, "event_recovery_lookup");
                verify(temp, metadata);
                require(linkat(directory, temp.c_str(), directory, target.c_str(), 0) == 0,
                        "event_recovery_publish");
            }
            verify(target, metadata);
            require(fsync(directory) == 0, "event_recovery_sync");
            // The existing catalog accepts only a single-link committed inode.
            require(unlinkat(directory, temp.c_str(), 0) == 0 || errno == ENOENT,
                    "event_recovery_partial_unlink");
            require(fsync(directory) == 0, "event_recovery_partial_sync");
            catalog->index(target);
            index_event(metadata);
            require(renameat(directory, name.c_str(), directory, (target + ".event.json").c_str())
                        == 0,
                    "event_recovery_metadata_publish");
            unlinkat(directory, temp.c_str(), 0);
            require(fsync(directory) == 0, "event_recovery_commit");
            ++recovered;
        }
        for (const auto& name : completed)
        {
            auto metadata = read_metadata(name);
            const auto target = metadata.value("artifact").toString().toStdString();
            require(event_artifact(target) && name == target + ".event.json",
                    "event_metadata_name");

            struct stat stat
            {
            };

            // A catalogued clip may have been removed. Reconcile reports missing;
            // a leftover metadata file must not recreate or authorize media.
            if (fstatat(directory, target.c_str(), &stat, AT_SYMLINK_NOFOLLOW) == 0)
            {
                bool indexed = false;
                try
                {
                    indexed = bool(catalog->open(target));
                }
                catch (const std::exception&)
                {
                }
                // The catalog already verifies the immutable inode identity.
                // Full content hashing is required only for pending/rebuilt entries.
                if (!indexed)
                {
                    verify(target, metadata);
                    catalog->index(target);
                }
                index_event(metadata);
            }
        }
        for (const auto& name : partials)
        {
            struct stat stat
            {
            };

            if (fstatat(directory, name.c_str(), &stat, AT_SYMLINK_NOFOLLOW) == 0)
            {
                require(S_ISREG(stat.st_mode) && stat.st_uid == geteuid(),
                        "event_partial_identity");
                require(unlinkat(directory, name.c_str(), 0) == 0, "event_partial_cleanup");
            }
        }
        require(fsync(directory) == 0, "event_recovery_directory_sync");
    }

    static GstPadProbeReturn check_write(GstPad* pad, GstPadProbeInfo* info, gpointer pointer)
    {
        auto& self = *static_cast<Impl*>(pointer);
        try
        {
            self.stage("write");
            const auto failure = self.guard->check_write(
                self.output, gst_buffer_get_size(GST_PAD_PROBE_INFO_BUFFER(info)));
            require(failure == RecordingStorageFailure::None, recording_storage_reason(failure));
            return GST_PAD_PROBE_OK;
        }
        catch (const std::exception& error)
        {
            auto* object = GST_OBJECT(pad);
            auto* detail =
                g_error_new_literal(GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_WRITE, error.what());
            auto* parent = gst_pad_get_parent(pad);
            gst_element_post_message(GST_ELEMENT(parent),
                                     gst_message_new_error(object, detail, nullptr));
            gst_object_unref(parent);
            g_error_free(detail);
            return GST_PAD_PROBE_DROP;
        }
    }
};

EventClipStore::EventClipStore(std::string path, RecordingStoragePolicy policy, EventStoreHook hook,
                               unsigned keep_files)
    : impl_(std::make_unique<Impl>())
{
    impl_->policy = policy;
    impl_->hook = std::move(hook);
    impl_->catalog = std::make_unique<detail::CatalogStore>(path);
    impl_->directory = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    require(impl_->directory >= 0, "event_directory_open");
    impl_->ownership = openat(
        impl_->directory, ".event-owner.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    require(impl_->ownership >= 0 && flock(impl_->ownership, LOCK_EX | LOCK_NB) == 0,
            "event_writer_busy");
    require(sqlite3_open_v2((path + "/.recordings.sqlite3").c_str(),
                            &impl_->event_index,
                            SQLITE_OPEN_READWRITE,
                            nullptr)
                == SQLITE_OK,
            "event_index_open");
    sqlite3_busy_timeout(impl_->event_index, 1000);
    require(
        sqlite3_exec(
            impl_->event_index,
            "CREATE TABLE IF NOT EXISTS event_clips(artifact TEXT PRIMARY KEY,occurred_ms INTEGER "
            "NOT NULL,kinds INTEGER NOT NULL,metadata TEXT NOT NULL);"
            "CREATE INDEX IF NOT EXISTS event_time ON event_clips(occurred_ms DESC,artifact DESC);",
            nullptr,
            nullptr,
            nullptr)
            == SQLITE_OK,
        "event_index_schema");
    impl_->keep_files = keep_files;
    if (keep_files)
        validate_recording_retention({true, keep_files, 0, policy});
    impl_->recover();
    impl_->catalog->reconcile();
    impl_->prune_deleted_metadata();
}

EventClipStore::~EventClipStore()
{
    abort();
}

void EventClipStore::begin(const std::string& artifact)
{
    require(event_artifact(artifact), "event_artifact_name");
    if (impl_->keep_files)
    {
        const auto result = impl_->catalog->maintain(
            {true, impl_->keep_files, 0, impl_->policy}, true, {});
        impl_->prune_deleted_metadata();
        if (result.reason == "retention_no_space")
            throw EventRetentionFull();
        require(result.passed, result.reason.c_str());
    }
    impl_->artifact = artifact;
    impl_->partial = artifact + ".partial";
    impl_->marker = ".event-" + artifact + ".pending";
    impl_->prepared = impl_->published = false;
    impl_->guard = std::make_unique<RecordingStorageGuard>(impl_->directory, impl_->policy);
    impl_->guard->begin();
    impl_->output = openat(impl_->directory,
                           impl_->partial.c_str(),
                           O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                           0600);
    require(impl_->output >= 0, "event_file_open");
}

void EventClipStore::attach(GstElement* sink)
{
    auto* pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, Impl::check_write, impl_.get(), nullptr);
    gst_object_unref(pad);
}

void EventClipStore::commit(QJsonObject metadata)
{
    require(impl_->guard->snapshot().failure == RecordingStorageFailure::None,
            "event_storage_failed");
    require(fsync(impl_->output) == 0, "event_file_sync");
    impl_->write_metadata(std::move(metadata));
    impl_->prepared = true;
    impl_->stage("prepared");
    require(
        linkat(
            impl_->directory, impl_->partial.c_str(), impl_->directory, impl_->artifact.c_str(), 0)
                == 0
            && fsync(impl_->directory) == 0,
        "event_publish");
    impl_->published = true;
    impl_->stage("published");
    require(unlinkat(impl_->directory, impl_->partial.c_str(), 0) == 0
                && fsync(impl_->directory) == 0,
            "event_partial_unlink");
    impl_->catalog->index(impl_->artifact);
    impl_->stage("catalogued");
    impl_->index_event(impl_->read_metadata(impl_->marker));
    impl_->stage("indexed");
    require(renameat(impl_->directory,
                     impl_->marker.c_str(),
                     impl_->directory,
                     (impl_->artifact + ".event.json").c_str())
                == 0,
            "event_metadata_commit");
    require(fsync(impl_->directory) == 0, "event_commit_sync");
    close(impl_->output);
    impl_->output = -1;
    impl_->guard.reset();
    impl_->artifact.clear();
}

void EventClipStore::abort()
{
    if (impl_->output >= 0)
    {
        close(impl_->output);
        impl_->output = -1;
    }
    // Durable preparation is a recovery decision. Never delete it after publish.
    if (!impl_->artifact.empty() && !impl_->prepared && !impl_->published)
    {
        unlinkat(impl_->directory, impl_->partial.c_str(), 0);
        unlinkat(impl_->directory, impl_->marker.c_str(), 0);
    }
    impl_->guard.reset();
}

QJsonArray EventClipStore::recent()
{
    return search({}, 0, 0).value("recent").toArray();
}

QJsonObject EventClipStore::search(const std::string& kind,
                                   std::int64_t from_ms,
                                   std::int64_t to_ms,
                                   const std::string& after)
{
    const int mask = kind_mask(kind);
    require(from_ms >= 0 && to_ms >= 0 && (!to_ms || from_ms <= to_ms), "event_search_time");
    std::int64_t anchor = INT64_MAX;
    std::string cursor = after;
    if (!cursor.empty())
    {
        Query lookup(impl_->event_index, "SELECT occurred_ms FROM event_clips WHERE artifact=?1");
        lookup.text(1, after);
        const int status = sqlite3_step(lookup.statement);
        require(status == SQLITE_ROW || status == SQLITE_DONE, "event_search_anchor");
        if (status == SQLITE_ROW)
            anchor = sqlite3_column_int64(lookup.statement, 0);
        else
            cursor.clear();
    }
    Query query(
        impl_->event_index,
        "SELECT e.artifact,e.metadata FROM event_clips e JOIN recordings r ON r.name=e.artifact "
        "WHERE (?1=0 OR (e.kinds & ?1)!=0) AND e.occurred_ms>=?2 AND (?3=0 OR e.occurred_ms<=?3) "
        "AND (?4='' OR e.occurred_ms<?5 OR (e.occurred_ms=?5 AND e.artifact<?4)) "
        "ORDER BY e.occurred_ms DESC,e.artifact DESC LIMIT 21");
    query.number(1, mask);
    query.number(2, from_ms);
    query.number(3, to_ms);
    query.text(4, cursor);
    query.number(5, anchor);
    QJsonArray rows;
    QString next;
    int result = SQLITE_ROW;
    while ((result = sqlite3_step(query.statement)) == SQLITE_ROW)
    {
        if (rows.size() == 20)
        {
            next = rows.last().toObject().value("artifact").toString();
            break;
        }
        const auto artifact = query.text(0);
        const auto metadata = query.text(1);
        auto row = QJsonDocument::fromJson(QByteArray::fromStdString(metadata)).object();
        require(row.value("artifact") == QString::fromStdString(artifact)
                    && row.value("schema").toInt() == 1,
                "event_index_metadata_invalid");
        try
        {
            auto file = impl_->catalog->open(artifact);
            row["status"] = "Ready";
        }
        catch (const std::exception&)
        {
            struct stat stat
            {
            };

            row["status"] =
                fstatat(impl_->directory, artifact.c_str(), &stat, AT_SYMLINK_NOFOLLOW) == 0
                    ? "Changed"
                    : "Missing";
        }
        rows.append(row);
    }
    require(result == SQLITE_DONE || rows.size() == 20, "event_search_read");
    return {{"recent", rows},
            {"next_cursor", next},
            {"filter", QString::fromStdString(kind)},
            {"from_utc_ms", QString::number(from_ms)},
            {"to_utc_ms", QString::number(to_ms)}};
}

QJsonObject EventClipStore::inventory()
{
    const auto state = impl_->catalog->reconcile();
    return {{"ready", qint64(state.ready)},
            {"missing", qint64(state.missing)},
            {"changed", qint64(state.changed)},
            {"orphan", qint64(state.orphan)},
            {"partial", qint64(state.partial)},
            {"unsafe", qint64(state.unsafe)},
            {"scan_truncated", state.scan_truncated}};
}

std::shared_ptr<RecordingFile> EventClipStore::open_committed(const std::string& artifact)
{
    require(event_artifact(artifact), "event_open_name");
    Query known(impl_->event_index, "SELECT 1 FROM event_clips WHERE artifact=?1");
    known.text(1, artifact);
    require(sqlite3_step(known.statement) == SQLITE_ROW, "event_not_indexed");
    return impl_->catalog->open(artifact);
}

unsigned EventClipStore::recovered() const
{
    return impl_->recovered;
}

int EventClipStore::file() const
{
    return impl_->output;
}
} // namespace rkrobot
