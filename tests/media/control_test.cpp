#include "media_control.hpp"
#include <iostream>
#include <stdexcept>
#include <thread>
using namespace rkrobot;
#define REQUIRE(x)                                                                                 \
    do                                                                                             \
    {                                                                                              \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)

struct Fake : IMediaPort
{
    unsigned starts{}, cancels{};
    bool accept{true};
    Operation op;

    bool start(const Operation& o, const Spec&) override
    {
        ++starts;
        op = o;
        return accept;
    }

    void cancel(const Operation&) override
    {
        ++cancels;
    }
};

int main()
{
    try
    {
        Fake m;
        Controller c(m, 4);
        const auto now = Clock::now();
        Request req{"operator", "a", 100, {15, 24}};
        const auto id = c.submit(req, now).task;
        REQUIRE(id != 0 && c.get(id)->state == State::Accepted && m.starts == 0);
        const auto deadline = c.get(id)->deadline;
        auto replay = c.submit(req, now + std::chrono::milliseconds(50));
        REQUIRE(replay.replay && replay.task == id && c.get(id)->deadline == deadline);
        auto different = req;
        different.spec.video_buffers++;
        REQUIRE(c.submit(different, now).error == Error::Conflict);
        different = req;
        different.ttl_ms++;
        REQUIRE(c.submit(different, now).error == Error::Conflict);
        different.request = "other";
        REQUIRE(c.submit(different, now).error == Error::Busy);
        c.tick(now);
        REQUIRE(c.get(id)->state == State::Preparing && m.starts == 1);
        auto stale = m.op;
        stale.generation++;
        c.on_event({stale, EventKind::Started, {}});
        REQUIRE(c.get(id)->state == State::Preparing);
        stale = m.op;
        stale.epoch = "old-process";
        c.on_event({stale, EventKind::Completed, {}});
        REQUIRE(c.get(id)->state == State::Preparing);
        c.on_event({m.op, EventKind::Started, {}});
        REQUIRE(c.get(id)->state == State::Running);
        REQUIRE(!c.cancel(id, "other-user"));
        REQUIRE(c.cancel(id, req.caller));
        REQUIRE(c.cancel(id, req.caller) && m.cancels == 1);
        c.on_event({m.op, EventKind::Started, {}});
        REQUIRE(c.get(id)->state == State::Cancelling);
        REQUIRE(c.submit(different, now).error == Error::Busy);
        c.on_event({m.op, EventKind::Stopped, {}});
        REQUIRE(c.get(id)->state == State::Cancelled);
        c.on_event({m.op, EventKind::Started, {}});
        REQUIRE(c.get(id)->state == State::Cancelled);
        REQUIRE(c.configure(0, {30, 48}) == Error::None);
        REQUIRE(c.configuration_revision() == 1 && c.configuration().video_buffers == 30);
        REQUIRE(c.configure(0, {15, 24}) == Error::StaleRevision);
        req.request = "b";
        auto second = c.submit(req, now).task;
        c.tick(now + std::chrono::milliseconds(101));
        REQUIRE(c.get(second)->state == State::Failed && m.starts == 1);
        req.request = "c";
        auto third = c.submit(req, now).task;
        c.tick(now);
        REQUIRE(c.configure(1, {15, 24}) == Error::Busy);
        c.tick(now + std::chrono::milliseconds(101));
        REQUIRE(c.get(third)->state == State::Cancelling);
        c.on_event({m.op, EventKind::Completed, {}});
        REQUIRE(c.get(third)->state == State::Failed && c.get(third)->error == Error::Deadline);
        req.request = "d";
        m.accept = false;
        auto fourth = c.submit(req, now).task;
        c.tick(now);
        REQUIRE(c.get(fourth)->state == State::Failed && c.get(fourth)->error == Error::Backend);
        req.request = "e";
        REQUIRE(c.submit(req, now).error == Error::Busy); // History bound; no hidden eviction.
        req.ttl_ms = 0;
        REQUIRE(c.submit(req, now).error == Error::InvalidArgument);
        bool guarded = false;
        std::thread wrong(
            [&]
            {
                try
                {
                    c.get(id);
                }
                catch (const std::logic_error&)
                {
                    guarded = true;
                }
            });
        wrong.join();
        REQUIRE(guarded);
        Fake m2;
        Controller c2(m2);
        REQUIRE(c.epoch() != c2.epoch());
        req.ttl_ms = 100;
        auto before_start = c2.submit(req, now).task;
        REQUIRE(c2.cancel(before_start, req.caller));
        c2.tick(now);
        REQUIRE(c2.get(before_start)->state == State::Cancelled && m2.starts == 0);
        Fake m3;
        Controller c3(m3);
        req.request = "commit-race";
        const auto recording = c3.submit(req, now).task;
        c3.tick(now);
        c3.on_event({m3.op, EventKind::Started, {}});
        c3.on_event({m3.op, EventKind::Finalizing, {}});
        REQUIRE(c3.get(recording)->state == State::Finalizing);
        REQUIRE(c3.cancel(recording, req.caller));
        c3.on_event(
            {m3.op, EventKind::Completed, "published before cancellation", true, "recording.mp4"});
        REQUIRE(c3.get(recording)->state == State::Completed
                && c3.get(recording)->artifact == "recording.mp4");
        std::cout << "control contract: PASS\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
