#include "media_control.hpp"
#include "task_store.hpp"
#include <sqlite3.h>
#include <cassert>
#include <filesystem>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using namespace rkrobot;

struct Port : IMediaPort
{
    unsigned starts{}, cancellations{};
    bool pressured{false};

    Error admission_error(const Request&) const override
    {
        return pressured ? Error::Busy : Error::None;
    }

    bool start(const Operation&, const Spec&) override
    {
        return false;
    }

    bool supports_request(const Request& request) const override
    {
        return request.kind != TaskKind::Media;
    }

    bool allows_parallel(const Request& a, const Request& b) const override
    {
        return a.kind != b.kind;
    }

    bool start_request(const Operation&, const Request&) override
    {
        ++starts;
        return true;
    }

    void cancel(const Operation&) override
    {
        ++cancellations;
    }
};

int main()
{
    char folder[] = "/tmp/rk-task-kinds-XXXXXX";
    assert(mkdtemp(folder));
    const auto path = std::string(folder) + "/tasks.sqlite";
    const auto now = Clock::now();
    Request recording{"1000:qt", "record", 0, {}, 0, TaskKind::Recording, std::string(64, 'a')};
    Request snapshot{"1000:qt", "capture", 5000, {}, 0, TaskKind::Snapshot, std::string(64, 'b')};
    std::string old_epoch;
    {
        Port port;
        SqliteTaskStore store(path);
        Controller owner(port, 64, &store);
        old_epoch = owner.epoch();
        auto invalid = recording;
        invalid.configuration_token.clear();
        assert(owner.submit(invalid, now).error == Error::InvalidArgument);
        const auto record = owner.submit(recording, now);
        const auto capture = owner.submit(snapshot, now);
        assert(record.error == Error::None && capture.error == Error::None);
        auto second = recording;
        second.request = "second-record";
        assert(owner.submit(second, now).error == Error::Busy);
        auto conflicting = recording;
        conflicting.configuration_token.assign(64, 'c');
        assert(owner.submit(conflicting, now).error == Error::Conflict);
        assert(owner.submit(recording, now).replay);
        port.pressured = true;
        auto refused = snapshot;
        refused.request = "pressure-refused";
        assert(owner.submit(refused, now).error == Error::Busy);
        assert(!owner.find(refused.caller, refused.request));
        assert(owner.submit(recording, now).replay);
        assert(owner.get(record.task));
        owner.tick(now);
        assert(port.starts == 2);
        const auto record_operation = owner.get(record.task)->operation;
        const auto capture_operation = owner.get(capture.task)->operation;
        owner.on_event({record_operation, EventKind::Started, {}});
        owner.tick(now + std::chrono::hours(48));
        assert(owner.get(record.task)->state == State::Running);
        assert(owner.get(capture.task)->state == State::Cancelling && port.cancellations == 1);
        owner.on_event({capture_operation, EventKind::Completed, {}, true, "saved.jpg"});
        assert(owner.get(capture.task)->state == State::Completed);
        assert(owner.get(capture.task)->artifact == "saved.jpg");
        // Leave the long-running record intent unfinished: next boot must not replay it.
    }
    {
        Port port;
        SqliteTaskStore store(path);
        Controller owner(port, 64, &store);
        assert(owner.epoch() != old_epoch);
        assert(owner.get(1)->state == State::Interrupted && owner.get(1)->request.ttl_ms == 0);
        assert(owner.get(1)->request.kind == TaskKind::Recording);
        assert(owner.get(1)->request.configuration_token == std::string(64, 'a'));
        assert(owner.get(2)->state == State::Completed && owner.get(2)->artifact == "saved.jpg");
        assert(owner.submit(recording, now).replay);
        owner.tick(now);
        assert(port.starts == 0);
    }
    // A real schema-v1 journal, including one legacy task, upgrades transactionally.
    const auto legacy = std::string(folder) + "/legacy.sqlite";
    sqlite3* db{};
    assert(sqlite3_open(legacy.c_str(), &db) == SQLITE_OK);
    assert(sqlite3_exec(
               db,
               "CREATE TABLE tasks(id INTEGER PRIMARY KEY,epoch TEXT NOT NULL,generation INTEGER "
               "NOT NULL,"
               "caller TEXT NOT NULL,request TEXT NOT NULL,ttl INTEGER NOT NULL,video INTEGER NOT "
               "NULL,"
               "audio INTEGER NOT NULL,duration INTEGER NOT NULL,lease INTEGER NOT NULL,sequence "
               "INTEGER NOT NULL,"
               "state INTEGER NOT NULL,error INTEGER NOT NULL,detail TEXT NOT NULL,artifact TEXT "
               "NOT NULL,"
               "UNIQUE(caller,request)); PRAGMA user_version=1; PRAGMA application_id=1380668465;"
               "INSERT INTO tasks "
               "VALUES(7,'00000000-0000-0000-0000-000000000001',7,'legacy','old',5000,15,24,0,0,0,"
               "5,0,'','old.mp4');",
               nullptr,
               nullptr,
               nullptr)
           == SQLITE_OK);
    sqlite3_close(db);
    assert(chmod(legacy.c_str(), 0600) == 0);
    {
        SqliteTaskStore store(legacy);
        const auto rows = store.load(64);
        assert(rows.size() == 1 && rows[0].operation.task == 7);
        assert(rows[0].request.kind == TaskKind::Media
               && rows[0].request.configuration_token.empty());
        assert(rows[0].artifact == "old.mp4");
    }
    {
        Port port;
        Controller owner(port);
        auto leased = recording;
        leased.lease_ms = 4000;
        const auto receipt = owner.submit(leased, now);
        assert(receipt.error == Error::None);
        owner.tick(now);
        port.pressured = true;
        assert(owner.renew(receipt.task, leased.caller, 1, now + std::chrono::seconds(1)).error
               == Error::None);
        assert(owner.cancel(receipt.task, leased.caller));
        assert(port.cancellations == 1);
    }
    std::filesystem::remove_all(folder);
    std::cout << "PASS: typed parallel tasks, indefinite lifetime, conflict, commit/cancel race, "
                 "recovery without replay and real v1 migration\n";
}
