#include "media_simulation.hpp"
#include <csignal>
#include <iostream>
#include <thread>
using namespace rkrobot;
static volatile std::sig_atomic_t interrupted = 0;

static void interrupt(int)
{
    interrupted = 1;
}

int main(int argc, char** argv)
{
    bool cancel_mode = false;
    if (argc == 2 && std::string(argv[1]) == "--help")
    {
        std::cout << "media_sim [--cancel]\nSynthetic video/audio to fakesinks only; no "
                     "device/network access.\n";
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--cancel")
    {
        cancel_mode = true;
    }
    else if (argc != 1)
    {
        std::cerr << "unsupported argument\n";
        return 2;
    }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    try
    {
        GstSimulation media;
        Controller control(media);
        const auto r = control.submit({"local-cli", "simulation", 5000, {30, 50}}, Clock::now());
        if (r.error != Error::None)
        {
            return 1;
        }
        State last = State::Accepted;
        std::cout << "{\"state\":\"Accepted\",\"task\":" << r.task << ",\"runtime_epoch\":\""
                  << control.epoch() << "\"}\n";
        const auto watchdog = Clock::now() + std::chrono::seconds(7);
        while (Clock::now() < watchdog)
        {
            control.tick(Clock::now());
            for (const auto& event : media.poll())
            {
                control.on_event(event);
            }
            auto state = control.get(r.task)->state;
            if (state != last)
            {
                std::cout << "{\"state\":\"" << name(state) << "\"}\n";
                last = state;
            }
            if (terminal(state))
            {
                const auto s = media.stats();
                std::cout << "{\"source\":\"synthetic\",\"video_buffers\":" << s.video_buffers
                          << ",\"audio_buffers\":" << s.audio_buffers
                          << ",\"pts_errors\":" << s.video_pts_errors + s.audio_pts_errors << "}\n";
                return state == State::Completed || state == State::Cancelled ? 0 : 1;
            }
            if (interrupted || (cancel_mode && state == State::Running))
            {
                control.cancel(r.task, "local-cli");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::cerr << "control watchdog\n";
        return 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
