#include "task_store.hpp"

#include <sqlite3.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>

namespace
{
using namespace rkrobot;
using namespace std::chrono_literals;

struct Media : IMediaPort
{
    unsigned starts{}, cancels{};
    Operation operation;
    std::string marker;
    bool crash_start{false};

    bool start(const Operation& op, const Spec&) override
    {
        ++starts;
        operation = op;
        if (!marker.empty())
        {
            std::ofstream output(marker, std::ios::app);
            output << "started\n";
        }
        if (crash_start)
        {
            _exit(79);
        }
        return true;
    }

    void cancel(const Operation&) override
    {
        ++cancels;
    }
};

struct FaultStore : ITaskStore
{
    SqliteTaskStore& actual;
    State target;
    bool crash;

    FaultStore(SqliteTaskStore& store, State state, bool exit)
        : actual(store),
          target(state),
          crash(exit)
    {
    }

    std::vector<Task> load(std::size_t capacity) override
    {
        return actual.load(capacity);
    }

    void save(const Task& task) override
    {
        if (task.state == target && !crash)
        {
            throw TaskStoreError("injected durable write failure");
        }
        actual.save(task);
        if (task.state == target && crash)
        {
            _exit(78);
        }
    }
};

void expect_store_error(const std::function<void()>& operation)
{
    bool rejected = false;
    try
    {
        operation();
    }
    catch (const TaskStoreError&)
    {
        rejected = true;
    }
    assert(rejected);
}

void lease_contract()
{
    Media media;
    Controller controller(media);
    const auto now = Clock::now();
    Request request{"operator", "lease", 1000, {30, 48}, 200};
    const auto id = controller.submit(request, now).task;
    controller.tick(now);
    controller.on_event({media.operation, EventKind::Started, {}});
    assert(controller.renew(id, "other", 1, now + 100ms).error == Error::NotFound);
    assert(controller.renew(id, request.caller, 1, now + 100ms).error == Error::None);
    const auto deadline = controller.get(id)->lease_deadline;
    assert(deadline == now + 300ms);
    assert(controller.renew(id, request.caller, 1, now + 150ms).replay);
    assert(controller.get(id)->lease_deadline == deadline);
    assert(controller.renew(id, request.caller, 3, now + 160ms).error == Error::StaleLease);
    assert(controller.renew(id, request.caller, 2, now + 300ms).error == Error::LeaseExpired);
    controller.tick(now + 301ms);
    assert(media.cancels == 1 && controller.get(id)->state == State::Cancelling);
    controller.on_event({media.operation, EventKind::Stopped, {}});
    assert(controller.get(id)->state == State::Failed);
    assert(controller.get(id)->error == Error::LeaseExpired);
    assert(controller.renew(id, request.caller, 2, now + 302ms).error == Error::AlreadyFinal);

    request.request = "global-limit";
    request.ttl_ms = 350;
    const auto limited = controller.submit(request, now).task;
    controller.tick(now);
    assert(controller.renew(limited, request.caller, 1, now + 190ms).error == Error::None);
    assert(controller.get(limited)->lease_deadline == now + 350ms);
    assert(controller.renew(limited, request.caller, 2, now + 340ms).error == Error::None);
    assert(controller.get(limited)->lease_deadline == now + 350ms);
    controller.tick(now + 351ms);
    assert(controller.get(limited)->error == Error::Deadline);

    Media unused;
    Controller before_start(unused);
    request.ttl_ms = 1000;
    const auto expired = before_start.submit(request, now).task;
    before_start.tick(now + 201ms);
    assert(unused.starts == 0 && before_start.get(expired)->error == Error::LeaseExpired);
}

void durable_contract(const std::filesystem::path& folder)
{
    const auto path = (folder / "durable.sqlite").string();
    Request request{"operator", "durable", 3000, {30, 48}, 1000};
    std::string old_epoch;
    std::uint64_t id{};
    {
        SqliteTaskStore store(path);
        Media media;
        Controller controller(media, 64, &store);
        old_epoch = controller.epoch();
        const auto now = Clock::now();
        id = controller.submit(request, now).task;
        controller.tick(now);
        controller.on_event({media.operation, EventKind::Started, {}});
        assert(controller.renew(id, request.caller, 1, now + 100ms).error == Error::None);
        controller.on_event({media.operation, EventKind::Completed, "committed", true, "a.mp4"});
        expect_store_error(
            [&]
            {
                SqliteTaskStore second(path);
            });
    }
    {
        SqliteTaskStore store(path);
        Media media;
        Controller controller(media, 64, &store);
        assert(controller.epoch() != old_epoch);
        const auto* task = controller.get(id);
        assert(task && task->state == State::Completed && task->artifact == "a.mp4");
        assert(task->operation.epoch == old_epoch && task->lease_sequence == 1);
        assert(!task->lease_deadline);
        const auto replay = controller.submit(request, Clock::now());
        assert(replay.replay && replay.task == id && media.starts == 0);
        auto conflict = request;
        conflict.lease_ms = 500;
        assert(controller.submit(conflict, Clock::now()).error == Error::Conflict);
        request.request = "unfinished";
        assert(controller.submit(request, Clock::now()).task > id);
        controller.tick(Clock::now());
    }
    {
        SqliteTaskStore store(path);
        Media media;
        Controller controller(media, 64, &store);
        const auto replay = controller.submit(request, Clock::now());
        assert(replay.replay && controller.get(replay.task)->state == State::Interrupted);
        assert(controller.get(replay.task)->error == Error::Interrupted && media.starts == 0);
        controller.tick(Clock::now());
        assert(media.starts == 0);
    }
}

void write_barrier_contract(const std::filesystem::path& folder)
{
    for (const auto target : {State::Accepted, State::Preparing})
    {
        const auto path = folder / (target == State::Accepted ? "accept.sqlite" : "intent.sqlite");
        SqliteTaskStore store(path.string());
        FaultStore failing(store, target, false);
        Media media;
        Controller controller(media, 64, &failing);
        expect_store_error(
            [&]
            {
                controller.submit({"operator", "blocked", 5000, {30, 48}}, Clock::now());
                controller.tick(Clock::now());
            });
        assert(media.starts == 0);
        if (target == State::Accepted)
        {
            assert(controller.get(1) == nullptr && store.load(64).empty());
        }
    }
}

void crash_contract(const std::filesystem::path& folder, unsigned mode)
{
    const auto path = folder / ("crash-" + std::to_string(mode) + ".sqlite");
    const auto marker = folder / ("effect-" + std::to_string(mode));
    Request request{"operator", "lost-ack", 5000, {30, 48}, 1000};
    const auto child = fork();
    assert(child >= 0);
    if (child == 0)
    {
        SqliteTaskStore actual(path.string());
        FaultStore crash(actual, mode == 0 ? State::Preparing : State::Completed, true);
        Media media;
        media.marker = marker.string();
        media.crash_start = mode == 1;
        Controller controller(media, 64, &crash);
        controller.submit(request, Clock::now());
        controller.tick(Clock::now());
        controller.on_event({media.operation, EventKind::Completed, "published", true, "b.mp4"});
        _exit(90);
    }
    int status{};
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
    assert(WEXITSTATUS(status) == (mode == 1 ? 79 : 78));
    SqliteTaskStore store(path.string());
    Media media;
    Controller recovered(media, 64, &store);
    const auto reply = recovered.submit(request, Clock::now());
    assert(reply.replay && media.starts == 0);
    assert(recovered.get(reply.task)->state == (mode == 2 ? State::Completed : State::Interrupted));
    assert(std::filesystem::exists(marker) == (mode != 0));
    recovered.tick(Clock::now());
    assert(media.starts == 0);
}

void checkpoint_storage_contract(const std::filesystem::path& folder)
{
    const auto path = folder / "checkpoint.sqlite";
    SqliteTaskStore store(path.string());
    Media media;
    Controller controller(media, 64, &store);
    const auto now = Clock::now();
    Request request{"operator", "checkpoint", 30000, {30, 48}, 5000};
    const auto id = controller.submit(request, now).task;
    controller.tick(now);
    controller.on_event({media.operation, EventKind::Started, {}});
    for (unsigned sequence = 1; sequence <= 160; ++sequence)
    {
        assert(controller.renew(id, request.caller, sequence, now + 100ms).error == Error::None);
    }
    const auto loaded = store.load(64);
    assert(loaded.size() == 1 && loaded.front().lease_sequence == 160);
    // Repeated durable updates must not leave an ever-growing WAL beside a small task DB.
    assert(std::filesystem::file_size(path.string() + "-wal") <= 300 * 1024);
}

void invalid_store_contract(const std::filesystem::path& folder)
{
    const auto path = folder / "corrupt.sqlite";
    {
        std::ofstream output(path);
        output << "not a sqlite database";
    }
    assert(chmod(path.c_str(), 0600) == 0);
    expect_store_error(
        [&]
        {
            SqliteTaskStore invalid(path.string());
        });
    std::ifstream input(path);
    std::string content((std::istreambuf_iterator<char>(input)), {});
    assert(content == "not a sqlite database");
    const auto future = folder / "future.sqlite";
    {
        SqliteTaskStore created(future.string());
    }
    sqlite3* db{};
    assert(sqlite3_open(future.c_str(), &db) == SQLITE_OK);
    assert(sqlite3_exec(db, "PRAGMA user_version=999", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
    expect_store_error(
        [&]
        {
            SqliteTaskStore invalid(future.string());
        });
}
} // namespace

int main()
{
    char pattern[] = "/tmp/rkrobot-task-journal-XXXXXX";
    const char* created = mkdtemp(pattern);
    assert(created);
    const std::filesystem::path folder(created);
    lease_contract();
    durable_contract(folder);
    write_barrier_contract(folder);
    for (unsigned mode = 0; mode < 3; ++mode)
    {
        crash_contract(folder, mode);
    }
    checkpoint_storage_contract(folder);
    invalid_store_contract(folder);
    std::filesystem::remove_all(folder);
    std::cout << "lease, durable receipts, crash barriers and fail-closed stores passed\n";
}
