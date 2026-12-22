#include "thread_policy.hpp"
#include "event_journal.hpp"
#include <sqlite3.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rkrobot
{
namespace
{
void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("Event journal storage failed");
    }
}

struct Statement
{
    sqlite3_stmt* value{};

    Statement(sqlite3* db, const char* sql)
    {
        require(sqlite3_prepare_v2(db, sql, -1, &value, nullptr) == SQLITE_OK);
    }

    ~Statement()
    {
        sqlite3_finalize(value);
    }

    void text(int index, const std::string& value)
    {
        require(sqlite3_bind_text(this->value, index, value.c_str(), value.size(), SQLITE_TRANSIENT)
                == SQLITE_OK);
    }
};

struct Storage
{
    sqlite3* db{};
    int lease{-1};

    ~Storage()
    {
        if (db)
        {
            sqlite3_close(db);
        }
        if (lease >= 0)
        {
            ::close(lease);
        }
    }

    void execute(const char* sql)
    {
        require(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
    }

    void open(const std::string& path)
    {
        const auto directory = std::filesystem::path(path).parent_path();
        std::filesystem::create_directories(directory);
        require(::chmod(directory.c_str(), 0700) == 0);
        lease = ::open((path + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        require(lease >= 0 && ::fchmod(lease, 0600) == 0 && ::flock(lease, LOCK_EX | LOCK_NB) == 0);
        const auto file = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        require(file >= 0);

        struct stat info
        {
        };

        const bool safe =
            ::fstat(file, &info) == 0 && S_ISREG(info.st_mode) && ::fchmod(file, 0600) == 0;
        ::close(file);
        require(safe);
        require(sqlite3_open_v2(path.c_str(),
                                &db,
                                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                                nullptr)
                == SQLITE_OK);
        sqlite3_busy_timeout(db, 100);
        sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 4096);
        execute("PRAGMA page_size=4096; PRAGMA max_page_count=1024;"
                "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL;");
        execute("CREATE TABLE IF NOT EXISTS events ("
                "id INTEGER PRIMARY KEY, utc_ms INTEGER NOT NULL, session TEXT NOT NULL,"
                "kind TEXT NOT NULL, entry_id INTEGER NOT NULL, detail TEXT NOT NULL,"
                "artifact TEXT NOT NULL)");
        Statement pages(db, "PRAGMA max_page_count");
        require(sqlite3_step(pages.value) == SQLITE_ROW
                && sqlite3_column_int(pages.value, 0) <= 1024);
        Statement size(db, "PRAGMA page_size");
        require(sqlite3_step(size.value) == SQLITE_ROW
                && sqlite3_column_int(size.value, 0) == 4096);
        execute("DELETE FROM events WHERE id NOT IN "
                "(SELECT id FROM events ORDER BY id DESC LIMIT 1000)");
    }

    void insert(const JournalEvent& event, const std::string& session)
    {
        Statement statement(db,
                            "INSERT INTO events(utc_ms,session,kind,entry_id,detail,artifact) "
                            "VALUES(?,?,?,?,?,?)");
        require(sqlite3_bind_int64(statement.value, 1, event.utc_ms) == SQLITE_OK);
        statement.text(2, session);
        statement.text(3, event.kind);
        require(sqlite3_bind_int64(statement.value, 4, event.entry) == SQLITE_OK);
        statement.text(5, event.detail);
        statement.text(6, event.artifact);
        require(sqlite3_step(statement.value) == SQLITE_DONE);
    }

    JournalSnapshot read()
    {
        JournalSnapshot state;
        state.phase = "Ready";
        Statement count(db, "SELECT count(*) FROM events");
        require(sqlite3_step(count.value) == SQLITE_ROW);
        state.retained = sqlite3_column_int64(count.value, 0);
        Statement recent(db,
                         "SELECT utc_ms,kind,entry_id,detail,artifact FROM events "
                         "ORDER BY id DESC LIMIT 8");
        int result;
        while ((result = sqlite3_step(recent.value)) == SQLITE_ROW)
        {
            JournalEvent event;
            event.utc_ms = sqlite3_column_int64(recent.value, 0);
            event.kind = reinterpret_cast<const char*>(sqlite3_column_text(recent.value, 1));
            event.entry = sqlite3_column_int64(recent.value, 2);
            event.detail = reinterpret_cast<const char*>(sqlite3_column_text(recent.value, 3));
            event.artifact = reinterpret_cast<const char*>(sqlite3_column_text(recent.value, 4));
            state.recent.push_back(std::move(event));
        }
        require(result == SQLITE_DONE);
        return state;
    }
};

bool valid(const JournalEvent& event)
{
    const bool kind = event.kind == "roi_enter" || event.kind == "roi_leave"
                      || event.kind == "capture_requested" || event.kind == "capture_saved"
                      || event.kind == "capture_failed" || event.kind == "capture_skipped";
    return kind && event.detail.size() <= 512 && event.artifact.size() <= 1024
           && event.entry <= INT64_MAX;
}
} // namespace

struct EventJournal::Impl
{
    std::string path, session;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::deque<JournalEvent> queue;
    JournalSnapshot state;
    bool stopping{};
    std::thread worker;

    void publish(JournalSnapshot fresh, unsigned written)
    {
        std::lock_guard<std::mutex> lock(mutex);
        state.phase = std::move(fresh.phase);
        state.retained = fresh.retained;
        state.recent = std::move(fresh.recent);
        state.written += written;
    }

    void run() noexcept
    {
        std::size_t batch_size = 0;
        bool committed = false;
        try
        {
            Storage storage;
            storage.open(path);
            publish(storage.read(), 0);
            for (;;)
            {
                std::deque<JournalEvent> batch;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    changed.wait(lock,
                                 [&]
                                 {
                                     return stopping || !queue.empty();
                                 });
                    if (queue.empty() && stopping)
                    {
                        break;
                    }
                    batch.swap(queue);
                }
                batch_size = batch.size();
                storage.execute("BEGIN IMMEDIATE");
                for (const auto& event : batch)
                {
                    storage.insert(event, session);
                }
                storage.execute("DELETE FROM events WHERE id NOT IN "
                                "(SELECT id FROM events ORDER BY id DESC LIMIT 1000)");
                storage.execute("COMMIT");
                committed = true;
                publish(storage.read(), batch_size);
                batch_size = 0;
                committed = false;
            }
        }
        catch (...)
        {
            std::lock_guard<std::mutex> lock(mutex);
            ++state.errors;
            state.dropped += queue.size();
            if (committed)
            {
                state.written += batch_size;
            }
            else
            {
                state.dropped += batch_size;
            }
            queue.clear();
            state.phase = "Error";
            stopping = true;
        }
    }
};

EventJournal::EventJournal(std::string path, std::string session)
    : impl_(std::make_unique<Impl>())
{
    if (!std::filesystem::path(path).is_absolute() || session.empty() || session.size() > 64)
    {
        throw std::invalid_argument("Absolute journal path and session ID required");
    }
    impl_->path = std::move(path);
    impl_->session = std::move(session);
    impl_->worker = std::thread(
        [this]
        {
            threads::apply(threads::Role::Storage);
            impl_->run();
        });
}

EventJournal::~EventJournal()
{
    close();
}

bool EventJournal::append(JournalEvent event)
{
    event.utc_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                       .count();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!valid(event) || impl_->stopping || impl_->queue.size() >= queue_limit)
    {
        ++impl_->state.dropped;
        return false;
    }
    impl_->queue.push_back(std::move(event));
    impl_->changed.notify_one();
    return true;
}

JournalSnapshot EventJournal::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto state = impl_->state;
    state.queued = impl_->queue.size();
    return state;
}

void EventJournal::close()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->stopping = true;
        impl_->changed.notify_one();
    }
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}
} // namespace rkrobot
