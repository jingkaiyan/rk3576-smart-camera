#include "media_simulation.hpp"
#include <dirent.h>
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

static unsigned fd_count()
{
    auto* dir = opendir("/proc/self/fd");
    if (!dir)
    {
        throw std::runtime_error("cannot inspect fds");
    }
    unsigned count = 0;
    while (readdir(dir))
    {
        ++count;
    }
    closedir(dir);
    return count;
}

static State execute(GstSimulation& media, Controller& control, Request r, bool cancel = false)
{
    const auto receipt = control.submit(r, Clock::now());
    REQUIRE(receipt.error == Error::None);
    const auto limit = Clock::now() + std::chrono::seconds(5);
    bool cancel_sent = false;
    while (Clock::now() < limit)
    {
        control.tick(Clock::now());
        for (const auto& e : media.poll())
        {
            control.on_event(e);
        }
        const auto* task = control.get(receipt.task);
        if (cancel && task->state == State::Running && !cancel_sent)
        {
            REQUIRE(control.cancel(receipt.task, r.caller));
            cancel_sent = true;
        }
        if (terminal(task->state))
        {
            return task->state;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("test watchdog");
}

int main()
{
    try
    {
        GstSimulation media;
        Controller control(media);
        REQUIRE(execute(media, control, {"test", "warmup", 3000, {6, 10}}) == State::Completed);
        const auto initial_fds = fd_count();
        for (unsigned n = 0; n < 8; ++n)
        {
            REQUIRE(execute(media, control, {"test", "normal" + std::to_string(n), 3000, {6, 10}})
                    == State::Completed);
            const auto s = media.stats();
            REQUIRE(s.video_buffers == 6 && s.audio_buffers == 10);
            REQUIRE(s.video_caps && s.audio_caps && s.video_segment && s.audio_segment);
            REQUIRE(!s.video_pts_errors && !s.audio_pts_errors);
            REQUIRE(
                execute(
                    media, control, {"test", "cancel" + std::to_string(n), 3000, {90, 150}}, true)
                == State::Cancelled);
        }
        REQUIRE(execute(media, control, {"test", "deadline", 50, {90, 150}}) == State::Failed);
        REQUIRE(execute(media, control, {"test", "restart", 3000, {6, 10}}) == State::Completed);
        REQUIRE(fd_count() == initial_fds);
        for (auto fault : {SimulationFault::StreamError, SimulationFault::BadCaps})
        {
            GstSimulation broken(fault);
            Controller fault_control(broken);
            REQUIRE(execute(broken, fault_control, {"test", "fault", 3000, {15, 24}})
                    == State::Failed);
            REQUIRE(execute(broken, fault_control, {"test", "fault-again", 3000, {15, 24}})
                    == State::Failed);
        }
        { // Destructor also cancels a live pipeline and joins its streaming tasks.
            GstSimulation early;
            REQUIRE(early.start({"destructor", 1, 1}, {1800, 3000}));
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        std::cout << "GStreamer simulated A/V lifecycle: PASS; fd count=" << initial_fds << '\n';
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
