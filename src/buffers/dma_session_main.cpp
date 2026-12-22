#include <sys/prctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Command = std::vector<std::string>;
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

struct Options
{
    std::string socket;
    Command capture;
    Command prepare;
    std::vector<Command> consumers;
};

Options parse(int argc, char** argv)
{
    if (argc < 6)
    {
        throw std::runtime_error("Missing session commands");
    }
    Options result;
    result.socket = argv[1];
    if (result.socket.empty() || result.socket.front() != '/' || result.socket.size() >= 108)
    {
        throw std::runtime_error("Session socket must be an absolute Unix socket path");
    }
    Command* current = nullptr;
    bool capture_seen = false;
    bool prepare_seen = false;
    for (int i = 2; i < argc; ++i)
    {
        const std::string item = argv[i];
        if (item == "--prepare")
        {
            if (prepare_seen)
                throw std::runtime_error("Only one preparation command is allowed");
            prepare_seen = true;
            current = &result.prepare;
        }
        else if (item == "--capture")
        {
            if (capture_seen)
            {
                throw std::runtime_error("Only one capture command is allowed");
            }
            capture_seen = true;
            current = &result.capture;
        }
        else if (item == "--consumer")
        {
            result.consumers.emplace_back();
            current = &result.consumers.back();
        }
        else
        {
            if (!current)
            {
                throw std::runtime_error("Command must follow a role marker");
            }
            current->push_back(item);
        }
    }
    if ((prepare_seen && result.prepare.empty()) || result.capture.empty() || result.consumers.empty()
        || result.consumers.size() > 2
        || std::any_of(result.consumers.begin(),
                       result.consumers.end(),
                       [](const auto& command)
                       {
                           return command.empty();
                       }))
    {
        throw std::runtime_error("Require one capture and one or two nonempty consumer commands");
    }
    return result;
}

struct Child
{
    pid_t pid{-1};
    pid_t group{-1};
    unsigned role{}; // 0: capture, 1/2: consumers. Never log URLs or complete argv.
    int status{};

    bool reap()
    {
        if (pid < 0)
        {
            return true;
        }
        const auto result = waitpid(pid, &status, WNOHANG);
        if (result == pid)
        {
            std::cout << "event=child_exit role=" << role << " pid=" << pid << " status=" << status
                      << std::endl;
            pid = -1;
            return true;
        }
        return false;
    }

    bool stop()
    {
        if (group < 0)
        {
            return true;
        }
        kill(-group, SIGTERM);
        auto deadline = Clock::now() + 3s;
        while (Clock::now() < deadline)
        {
            if (retired())
            {
                return true;
            }
            std::this_thread::sleep_for(20ms);
        }
        std::cerr << "event=child_kill role=" << role << " group=" << group << std::endl;
        kill(-group, SIGKILL);
        deadline = Clock::now() + 1s;
        while (Clock::now() < deadline)
        {
            if (retired())
            {
                return true;
            }
            std::this_thread::sleep_for(20ms);
        }
        // A task stuck in the kernel must never be treated as successfully retired.
        std::cerr << "event=retirement_failed role=" << role << " pid=" << pid << std::endl;
        return false;
    }

    bool retired()
    {
        if (!reap())
        {
            return false;
        }
        // As a subreaper, collect workers orphaned by a failed consumer as well.
        int worker_status = 0;
        while (waitpid(-group, &worker_status, WNOHANG) > 0)
        {
        }
        if (kill(-group, 0) == 0 || errno != ESRCH)
        {
            return false;
        }
        group = -1;
        return true;
    }
};

Child spawn(const Command& command,
            unsigned role,
            const std::string& socket,
            int ready_read = -1,
            int ready_write = -1)
{
    std::vector<char*> arguments;
    for (const auto& item : command)
    {
        arguments.push_back(const_cast<char*>(item.c_str()));
    }
    arguments.push_back(nullptr);
    const auto parent = getpid();
    const auto pid = fork();
    if (pid < 0)
    {
        throw std::runtime_error("Cannot fork session child");
    }
    if (pid == 0)
    {
        std::signal(SIGTERM, SIG_DFL);
        std::signal(SIGINT, SIG_DFL);
        if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent)
        {
            _exit(125);
        }
        if (role == 0)
        {
            close(ready_read);
            if (dup2(ready_write, 3) < 0)
            {
                _exit(125);
            }
            if (ready_write != 3)
            {
                close(ready_write);
            }
            if (setenv("RKROBOT_DMA_READY_FD", "3", 1))
            {
                _exit(125);
            }
            unsetenv("RKROBOT_DMA_SOCKET");
        }
        else
        {
            unsetenv("RKROBOT_DMA_READY_FD");
            if (setenv("RKROBOT_DMA_SOCKET", socket.c_str(), 1))
            {
                _exit(125);
            }
        }
        execvp(arguments.front(), arguments.data());
        _exit(127);
    }
    setpgid(pid, pid);
    std::cout << "event=child_start role=" << role << " pid=" << pid << std::endl;
    return {pid, pid, role, 0};
}

class Session
{
  public:
    ~Session()
    {
        stop();
    }

    bool start(const Options& options)
    {
        if (!options.prepare.empty())
        {
            auto prepare = spawn(options.prepare, 3, options.socket);
            const auto deadline = Clock::now() + 15s;
            while (!interrupted && !prepare.reap() && Clock::now() < deadline)
                std::this_thread::sleep_for(20ms);
            if (interrupted || !prepare.reap())
            {
                prepare.stop();
                return false;
            }
            if (!clean(prepare.status) || !prepare.retired())
            {
                prepare.stop();
                return false;
            }
        }
        int ready[2];
        if (pipe2(ready, O_CLOEXEC | O_NONBLOCK))
        {
            throw std::runtime_error("Cannot open readiness pipe");
        }
        try
        {
            capture_ = spawn(options.capture, 0, options.socket, ready[0], ready[1]);
        }
        catch (...)
        {
            close(ready[0]);
            close(ready[1]);
            throw;
        }
        close(ready[1]);
        const auto deadline = Clock::now() + 5s;
        bool prepared = false;
        while (!interrupted && Clock::now() < deadline && !capture_.reap())
        {
            const auto bytes = read(ready[0], &generation_, sizeof(generation_));
            if (bytes == sizeof(generation_) && generation_ != 0)
            {
                prepared = true;
                break;
            }
            if (bytes == 0 || (bytes < 0 && errno != EAGAIN && errno != EINTR))
            {
                break;
            }
            if (bytes > 0)
            {
                break;
            }
            std::this_thread::sleep_for(20ms);
        }
        close(ready[0]);
        if (!prepared)
        {
            std::cerr << "event=capture_not_ready" << std::endl;
            return false;
        }
        std::cout << "event=generation_ready generation=" << generation_ << std::endl;
        for (unsigned i = 0; i < options.consumers.size(); ++i)
        {
            consumers_.push_back(spawn(options.consumers[i], i + 1, options.socket));
        }
        std::cout << "event=session_running generation=" << generation_ << std::endl;
        return true;
    }

    // 0 means running; 1 means deliberate clean exit; 2 means a failed role.
    unsigned poll()
    {
        if (capture_.reap())
        {
            return clean(capture_.status) ? 1 : 2;
        }
        for (auto& child : consumers_)
        {
            if (child.reap())
            {
                return clean(child.status) ? 1 : 2;
            }
        }
        return 0;
    }

    bool stop(bool failed = true)
    {
        // Fault: stop ISP writes first. Clean exit: let consumers flush encoders first.
        bool retired = true;
        if (failed)
        {
            retired = capture_.stop();
        }
        for (auto& child : consumers_)
        {
            retired = child.stop() && retired;
        }
        if (!failed)
        {
            retired = capture_.stop() && retired;
        }
        return retired;
    }

  private:
    static bool clean(int status)
    {
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    Child capture_;
    std::vector<Child> consumers_;
    std::uint64_t generation_{};
};

int supervise(const Options& options)
{
    std::deque<Clock::time_point> failures;
    while (!interrupted)
    {
        Session session;
        unsigned reason = 2;
        if (session.start(options))
        {
            while (!interrupted && (reason = session.poll()) == 0)
            {
                std::this_thread::sleep_for(20ms);
            }
        }
        if (!session.stop(!interrupted && reason != 1))
        {
            return 1;
        }
        if (interrupted || reason == 1)
        {
            std::cout << "event=session_stopped" << std::endl;
            return 0;
        }
        const auto now = Clock::now();
        while (!failures.empty() && now - failures.front() >= 60s)
        {
            failures.pop_front();
        }
        if (failures.size() >= 3)
        {
            std::cerr << "event=restart_budget_exhausted window_seconds=60" << std::endl;
            return 1;
        }
        failures.push_back(now);
        const auto delay = 250ms * (1u << (failures.size() - 1));
        std::cout << "event=restart_scheduled delay_ms=" << delay.count() << std::endl;
        const auto next = Clock::now() + delay;
        while (!interrupted && Clock::now() < next)
        {
            std::this_thread::sleep_for(20ms);
        }
    }
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const auto options = parse(argc, argv);
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        if (prctl(PR_SET_CHILD_SUBREAPER, 1))
        {
            throw std::runtime_error("Cannot adopt failed consumer workers");
        }
        return supervise(options);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n'
                  << "usage: dma_session SOCKET [--prepare PROGRAM ARGS] --capture PROGRAM ARGS --consumer PROGRAM ARGS "
                     "[--consumer PROGRAM ARGS]\n";
        return 1;
    }
}
