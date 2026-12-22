#include "event_journal.hpp"
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

using namespace std::chrono_literals;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

template <class Predicate> void await(Predicate ready)
{
    const auto deadline = std::chrono::steady_clock::now() + 6s;
    while (!ready())
    {
        require(std::chrono::steady_clock::now() < deadline, "Journal test timed out");
        std::this_thread::sleep_for(5ms);
    }
}

int main()
{
    char folder[] = "/tmp/rk-events-XXXXXX";
    require(mkdtemp(folder), "Temporary directory failed");
    try
    {
        const auto path = std::string(folder) + "/events.sqlite";
        {
            rkrobot::EventJournal journal(path, "first-session");
            await(
                [&]
                {
                    return journal.snapshot().phase != "Starting";
                });
            require(journal.snapshot().phase == "Ready", "Journal not ready");
            rkrobot::EventJournal duplicate(path, "duplicate");
            await(
                [&]
                {
                    return duplicate.snapshot().phase == "Error";
                });
            require(journal.snapshot().errors == 0, "Duplicate writer disturbed owner");
            require(!journal.append({"not-an-event", {}, {}, 0}), "Invalid event accepted");
            for (std::uint64_t group = 0; group < 69; ++group)
            {
                for (unsigned index = 0; index < 16; ++index)
                {
                    require(journal.append({"capture_saved",
                                            "Committed",
                                            "/synthetic/it's'quoted.jpg",
                                            group * 16 + index + 1}),
                            "Valid event dropped");
                }
                await(
                    [&]
                    {
                        return journal.snapshot().written == (group + 1) * 16;
                    });
            }
            journal.close();
            const auto state = journal.snapshot();
            require(state.retained == 1000 && state.errors == 0 && state.written == 1104,
                    "Retention or commit count incorrect");
            require(state.recent.size() == 8 && state.recent.front().entry == 1104
                        && state.recent.front().artifact == "/synthetic/it's'quoted.jpg",
                    "Newest records or prepared binding corrupted");

            struct stat metadata
            {
            };

            require(::stat(path.c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0600,
                    "Database permissions incorrect");
            require(metadata.st_size <= 4096 * 1024, "Database exceeded page limit");
        }
        {
            rkrobot::EventJournal reopened(path, "second-session");
            await(
                [&]
                {
                    return reopened.snapshot().phase != "Starting";
                });
            require(reopened.snapshot().retained == 1000
                        && reopened.snapshot().recent.front().entry == 1104,
                    "Reopening lost history");
        }
        {
            const auto blocked_path = std::string(folder) + "/blocked.sqlite";
            rkrobot::EventJournal blocked(blocked_path, "busy-session");
            await(
                [&]
                {
                    return blocked.snapshot().phase == "Ready";
                });
            sqlite3* lock{};
            require(sqlite3_open(blocked_path.c_str(), &lock) == SQLITE_OK, "Lock fixture failed");
            require(sqlite3_exec(lock, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK,
                    "Write lock failed");
            for (unsigned index = 0; index < 512; ++index)
            {
                blocked.append({"roi_enter", {}, {}, index});
                require(blocked.snapshot().queued <= blocked.queue_limit, "Queue grew unbounded");
            }
            await(
                [&]
                {
                    return blocked.snapshot().errors > 0;
                });
            require(blocked.snapshot().dropped == 512 && blocked.snapshot().queued == 0,
                    "Failed/overflow records were hidden");
            sqlite3_exec(lock, "ROLLBACK", nullptr, nullptr, nullptr);
            sqlite3_close(lock);
        }
        std::filesystem::remove_all(folder);
        std::cout << "PASS persistence, retention, bound parameters, permissions, writer lease and "
                     "busy/overflow\n";
        return 0;
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
        std::filesystem::remove_all(folder);
        return 1;
    }
}
