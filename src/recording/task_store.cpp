#include "store_compat.hpp"
#include "task_store.hpp"

#include <sqlite3.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <limits>

namespace rkrobot
{
namespace
{
constexpr unsigned max_rows = 64;
constexpr sqlite3_int64 application_id = 0x524b5431; // RKT1

void require(bool condition)
{
    if (!condition)
    {
        throw TaskStoreError("task journal unavailable or invalid");
    }
}

void execute(sqlite3* db, const char* sql)
{
    require(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

class Statement
{
  public:
    sqlite3_stmt* value{nullptr};

    Statement(sqlite3* db, const char* sql)
    {
        require(sqlite3_prepare_v2(db, sql, -1, &value, nullptr) == SQLITE_OK);
    }

    ~Statement()
    {
        sqlite3_finalize(value);
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void text(int index, const std::string& data)
    {
        require(sqlite3_bind_text(value, index, data.data(), data.size(), SQLITE_TRANSIENT)
                == SQLITE_OK);
    }

    void number(int index, std::uint64_t data)
    {
        require(data <= static_cast<std::uint64_t>(INT64_MAX));
        require(sqlite3_bind_int64(value, index, static_cast<sqlite3_int64>(data)) == SQLITE_OK);
    }
};

sqlite3_int64 scalar(sqlite3* db, const char* sql)
{
    Statement query(db, sql);
    require(sqlite3_step(query.value) == SQLITE_ROW);
    return sqlite3_column_int64(query.value, 0);
}

std::string text(sqlite3_stmt* row, int column, std::size_t maximum)
{
    require(sqlite3_column_type(row, column) == SQLITE_TEXT);
    const auto length = sqlite3_column_bytes(row, column);
    require(length >= 0 && static_cast<std::size_t>(length) <= maximum);
    const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(row, column));
    require(data != nullptr);
    std::string result(data, static_cast<std::size_t>(length));
    require(result.find('\0') == std::string::npos);
    return result;
}

std::uint64_t integer(sqlite3_stmt* row, int column, std::uint64_t maximum)
{
    require(sqlite3_column_type(row, column) == SQLITE_INTEGER);
    const auto value = sqlite3_column_int64(row, column);
    require(value >= 0 && static_cast<std::uint64_t>(value) <= maximum);
    return static_cast<std::uint64_t>(value);
}
} // namespace

struct SqliteTaskStore::Impl
{
    sqlite3* db{nullptr};
    int descriptor{-1};
    std::size_t capacity{max_rows};

    ~Impl()
    {
        if (db)
        {
            sqlite3_close_v2(db);
        }
        if (descriptor >= 0)
        {
            close(descriptor);
        }
    }

    void initialize(const std::string& path)
    {
        const auto parent = std::filesystem::path(path).parent_path();

        struct stat directory
        {
        };

        require(!parent.empty() && stat(parent.c_str(), &directory) == 0
                && S_ISDIR(directory.st_mode) && directory.st_uid == getuid()
                && (directory.st_mode & 0077) == 0);
        descriptor = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);

        struct stat file
        {
        };

        require(descriptor >= 0 && fstat(descriptor, &file) == 0 && S_ISREG(file.st_mode)
                && file.st_uid == getuid() && (file.st_mode & 0777) == 0600 && file.st_nlink == 1
                && file.st_size <= 2 * 1024 * 1024);
        require(flock(descriptor, LOCK_EX | LOCK_NB) == 0);
        const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX
                          | SQLITE_OPEN_NOFOLLOW;
        require(sqlite3_open_v2(path.c_str(), &db, flags, nullptr) == SQLITE_OK);
        sqlite3_busy_timeout(db, 100);
        sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 16384);
        sqlite3_limit(db, SQLITE_LIMIT_SQL_LENGTH, 16384);
        require(sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr) == SQLITE_OK);
        require(sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, nullptr) == SQLITE_OK);

        struct stat opened
        {
        };

        require(stat(path.c_str(), &opened) == 0 && opened.st_ino == file.st_ino
                && opened.st_dev == file.st_dev);
        const auto version = scalar(db, "PRAGMA user_version");
        const auto identity = scalar(db, "PRAGMA application_id");
        require(scalar(db, "PRAGMA page_size") == 4096);
        if (file.st_size == 0)
        {
            require(version == 0 && identity == 0);
        }
        else
        {
            require((version == 1 || version == 2) && identity == application_id);
            Statement check(db, "PRAGMA quick_check");
            require(sqlite3_step(check.value) == SQLITE_ROW && text(check.value, 0, 256) == "ok");
        }
        // Durable WAL commits avoid syncing journal creation/removal on every UI update.
        execute(db,
                "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
                "PRAGMA wal_autocheckpoint=64; PRAGMA journal_size_limit=262144;"
                "PRAGMA max_page_count=512; PRAGMA temp_store=MEMORY");
        require(scalar(db, "PRAGMA max_page_count") == 512);
        if (file.st_size == 0)
        {
            execute(db,
                    "BEGIN IMMEDIATE;"
                    "CREATE TABLE tasks("
                    "id INTEGER PRIMARY KEY,epoch TEXT NOT NULL,generation INTEGER NOT NULL,"
                    "caller TEXT NOT NULL,request TEXT NOT NULL,ttl INTEGER NOT NULL,"
                    "video INTEGER NOT NULL,audio INTEGER NOT NULL,duration INTEGER NOT NULL,"
                    "lease INTEGER NOT NULL,sequence INTEGER NOT NULL,state INTEGER NOT NULL,"
                    "error INTEGER NOT NULL,detail TEXT NOT NULL,artifact TEXT NOT NULL,"
                    "UNIQUE(caller,request));"
                    "PRAGMA user_version=1; PRAGMA application_id=1380668465; COMMIT;");
        }
        if (scalar(db, "PRAGMA user_version") == 1)
        {
            // Both columns and version change are atomic; v1 task identities survive.
            execute(db,
                    "BEGIN IMMEDIATE;"
                    "ALTER TABLE tasks ADD COLUMN kind INTEGER NOT NULL DEFAULT 0;"
                    "ALTER TABLE tasks ADD COLUMN context TEXT NOT NULL DEFAULT '';"
                    "PRAGMA user_version=2; COMMIT;");
        }
        prepareStoreExtension(db, true);
    }
};

SqliteTaskStore::SqliteTaskStore(const std::string& path)
    : impl_(std::make_unique<Impl>())
{
    impl_->initialize(path);
}

SqliteTaskStore::~SqliteTaskStore() = default;

std::vector<Task> SqliteTaskStore::load(std::size_t capacity)
{
    require(capacity > 0 && capacity <= max_rows);
    impl_->capacity = capacity;
    const auto count = scalar(impl_->db, "SELECT count(*) FROM tasks");
    require(count <= static_cast<sqlite3_int64>(capacity));
    Statement query(impl_->db,
                    "SELECT id,epoch,generation,caller,request,ttl,video,audio,"
                    "duration,lease,sequence,state,error,detail,artifact,kind,context "
                    "FROM tasks ORDER BY id");
    std::vector<Task> result;
    int code;
    while ((code = sqlite3_step(query.value)) == SQLITE_ROW)
    {
        auto* row = query.value;
        Task task{};
        task.operation = {
            text(row, 1, 36), integer(row, 0, INT64_MAX - 1), integer(row, 2, INT64_MAX)};
        task.request = {text(row, 3, 64),
                        text(row, 4, 64),
                        static_cast<unsigned>(integer(row, 5, 30000)),
                        {static_cast<unsigned>(integer(row, 6, 1800)),
                         static_cast<unsigned>(integer(row, 7, 3000)),
                         static_cast<unsigned>(integer(row, 8, 20000))},
                        static_cast<unsigned>(integer(row, 9, 5000))};
        task.lease_sequence = integer(row, 10, INT64_MAX);
        task.state =
            static_cast<State>(integer(row, 11, static_cast<unsigned>(State::Interrupted)));
        task.error = static_cast<Error>(integer(row, 12, static_cast<unsigned>(Error::StaleLease)));
        task.detail = text(row, 13, 4096);
        task.artifact = text(row, 14, 4096);
        task.request.kind = static_cast<TaskKind>(integer(row, 15, 3));
        task.request.configuration_token = text(row, 16, 64);
        require(result.size() < capacity);
        result.push_back(std::move(task));
    }
    require(code == SQLITE_DONE);
    return result;
}

void SqliteTaskStore::save(const Task& task)
{
    require(task.detail.size() <= 4096 && task.artifact.size() <= 4096);
    execute(impl_->db, "BEGIN IMMEDIATE");
    try
    {
        // Close cursors before COMMIT; a live SELECT prevents automatic WAL checkpoints.
        {
            const auto count = scalar(impl_->db, "SELECT count(*) FROM tasks");
            Statement exists(impl_->db, "SELECT count(*) FROM tasks WHERE id=?1");
            exists.number(1, task.operation.task);
            require(sqlite3_step(exists.value) == SQLITE_ROW);
            const bool present = sqlite3_column_int(exists.value, 0) != 0;
            require(present || count < static_cast<sqlite3_int64>(impl_->capacity));
            Statement write(
                impl_->db,
                "INSERT INTO tasks "
                "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14,?15,?16,?17) "
                "ON CONFLICT(id) DO UPDATE SET sequence=excluded.sequence,state=excluded.state,"
                "error=excluded.error,detail=excluded.detail,artifact=excluded.artifact "
                "WHERE epoch=excluded.epoch AND generation=excluded.generation "
                "AND caller=excluded.caller "
                "AND request=excluded.request AND ttl=excluded.ttl AND video=excluded.video "
                "AND audio=excluded.audio AND duration=excluded.duration AND lease=excluded.lease "
                "AND kind=excluded.kind AND context=excluded.context AND "
                "sequence<=excluded.sequence");
            write.number(1, task.operation.task);
            write.text(2, task.operation.epoch);
            write.number(3, task.operation.generation);
            write.text(4, task.request.caller);
            write.text(5, task.request.request);
            write.number(6, task.request.ttl_ms);
            write.number(7, task.request.spec.video_buffers);
            write.number(8, task.request.spec.audio_buffers);
            write.number(9, task.request.spec.duration_ms);
            write.number(10, task.request.lease_ms);
            write.number(11, task.lease_sequence);
            write.number(12, static_cast<unsigned>(task.state));
            write.number(13, static_cast<unsigned>(task.error));
            write.text(14, task.detail);
            write.text(15, task.artifact);
            write.number(16, static_cast<unsigned>(task.request.kind));
            write.text(17, task.request.configuration_token);
            require(sqlite3_step(write.value) == SQLITE_DONE && sqlite3_changes(impl_->db) == 1);
        }
        execute(impl_->db, "COMMIT");
    }
    catch (...)
    {
        sqlite3_exec(impl_->db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}
} // namespace rkrobot
