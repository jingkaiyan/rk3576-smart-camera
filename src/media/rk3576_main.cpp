#include "local_socket_guard.hpp"
#include "media_simulation.hpp"
#include "media_recorder.hpp"
#include "media_protocol.hpp"
#include "media_stream.hpp"
#include "shared_audio_source.hpp"
#include "task_store.hpp"
#if RKROBOT_DDS_CONTROL
#include "dds_control_server.hpp"
#endif
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <arpa/inet.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace
{
using namespace rkrobot;

struct Fd
{
    int descriptor{-1};

    explicit Fd(int v = -1)
        : descriptor(v)
    {
    }

    ~Fd()
    {
        if (descriptor >= 0)
        {
            ::close(descriptor);
        }
    }

    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
};

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(std::string(message) + ": " + std::strerror(errno));
    }
}

void wake(int fd)
{
    const std::uint64_t one = 1;
    ssize_t result;
    do
    {
        result = write(fd, &one, sizeof(one));
    } while (result < 0 && errno == EINTR);
    // EAGAIN means the event counter already has pending wakeups.
}

void drain_counter(int fd)
{
    std::uint64_t count;
    while (read(fd, &count, sizeof(count)) < 0 && errno == EINTR)
    {
    }
}

struct Work
{
    std::uint64_t connection;
    ipc::Command command;
    unsigned uid;
    Clock::time_point received;
};

struct Response
{
    std::uint64_t connection;
    std::string payload;
};

struct ProgramOptions
{
#if RKROBOT_DDS_CONTROL
    rkrobot::ddscontrol::Options dds;
    bool dds_enabled{false};
#endif
    std::string socket_path;
    std::string task_store_path;
    std::string backend = "simulation";
    std::string artifact_dir;
    unsigned capacity = 64;
    unsigned timeout = 2000;
    unsigned write_chunk = 16384;
    CaptureSettings capture;
    std::string stream_url;
    bool streaming{false};
    bool shared_audio{false};
    bool local_playback{false};
    StreamDirection direction{StreamDirection::Publish};
    bool show_help = false;
};

StreamOptions stream_options(const ProgramOptions& options)
{
    return {options.direction, options.capture, options.stream_url, options.local_playback};
}

std::string backend_label(const ProgramOptions& options)
{
    if (options.streaming)
    {
        return stream_backend_name(stream_options(options));
    }
    if (!options.artifact_dir.empty())
    {
        return recording_backend_name(options.capture);
    }
    return "host_synthetic_only";
}

struct MediaBackend
{
    std::unique_ptr<IMediaPort> media;
    IRecordingControl* recording{nullptr};
    IStreamControl* streaming{nullptr};
};

MediaBackend create_backend(const ProgramOptions& options)
{
    std::unique_ptr<IMediaPort> media;
    IRecordingControl* recording = nullptr;
    IStreamControl* streaming = nullptr;
    if (options.streaming)
    {
        auto stream = std::make_unique<GstStream>(stream_options(options));
        streaming = stream.get();
        media = std::move(stream);
    }
    else if (options.artifact_dir.empty())
    {
#if RKROBOT_HAS_SIMULATION
        media = std::make_unique<GstSimulation>();
#else
        throw std::invalid_argument("simulation is disabled in this build");
#endif
    }
    else
    {
        RecorderOptions recorder_options;
        recorder_options.capture = options.capture;
        auto recorder = std::make_unique<GstRecorder>(options.artifact_dir, recorder_options);
        recording = recorder.get();
        media = std::move(recorder);
    }
    return {std::move(media), recording, streaming};
}

class ControlWorker
{
  public:
    ControlWorker(int notify, const ProgramOptions& options)
        : notify_(notify),
          capacity_(options.capacity),
          options_(options)
    {
        auto ready = startup_.get_future();
        worker_ = std::thread(
            [this]
            {
                run();
            });
        try
        {
            ready.get();
        }
        catch (...)
        {
            worker_.join();
            throw;
        }
    }

    ~ControlWorker()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_one();
        worker_.join();
    }

    bool submit(Work work)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Includes queued, executing and replies awaiting the reactor: no hidden unbounded queue.
        if (stopping_ || outstanding_ >= capacity_)
        {
            return false;
        }
        ++outstanding_;
        queue_.push_back(std::move(work));
        cv_.notify_one();
        return true;
    }

    std::deque<Response> take()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::deque<Response> out;
        out.swap(replies_);
        outstanding_ -= out.size();
        return out;
    }

  private:
    // 批量取命令、执行协议、交付回复保持独立，锁不覆盖媒体调用。
    void dispatch_work(Controller& controller,
                       Work& work,
                       IRecordingControl* recording,
                       IStreamControl* streaming)
    {
        std::string reply;
        try
        {
            reply = ipc::dispatch(controller,
                                  work.command,
                                  work.uid,
                                  work.received,
                                  recording,
                                  streaming,
                                  options_.capture.shared_audio.get());
        }
        catch (const TaskStoreError&)
        {
            throw; // Durable admission failed: stop the owner and clean up media.
        }
        catch (const std::exception&)
        {
            reply = ipc::rejection(work.command.request_id, "InternalError");
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            replies_.push_back({work.connection, std::move(reply)});
        }
        wake(notify_);
    }

#if RKROBOT_DDS_CONTROL
    std::string dispatch_dds(Controller& controller,
                             const rkrobot::ddscontrol::Message& message,
                             IRecordingControl* recording,
                             IStreamControl* streaming)
    {
        std::string request_id;
        try
        {
            const auto command = ipc::decode(message.body);
            request_id = command.request_id;
            if (command.kind != ipc::Kind::Status && message.expected_epoch != controller.epoch())
            {
                return ipc::rejection(request_id, "StaleEpoch");
            }
            const auto wall_now = rkrobot::ddscontrol::unix_milliseconds();
            const auto age = wall_now > message.sent_ms ? wall_now - message.sent_ms : 0;
            const auto received = Clock::now() - std::chrono::milliseconds(age);
            return ipc::dispatch(controller,
                                 command,
                                 getuid(),
                                 received,
                                 recording,
                                 streaming,
                                 options_.capture.shared_audio.get());
        }
        catch (const std::invalid_argument&)
        {
            return ipc::rejection(request_id, "InvalidArgument");
        }
    }
#endif

    bool process_command_batch(Controller& controller,
                               IRecordingControl* recording,
                               IStreamControl* streaming)
    {
        for (unsigned n = 0; n < 4; ++n)
        {
            std::optional<Work> work;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_)
                {
                    return false; // 外层退出后，媒体析构负责取消任务并等待工作线程。
                }
                if (queue_.empty())
                {
                    break;
                }
                work = std::move(queue_.front());
                queue_.pop_front();
            }
            dispatch_work(controller, *work, recording, streaming);
        }
        return true;
    }

    void run()
    {
        bool initialized = false;
        try
        {
            if (options_.shared_audio)
            {
                options_.capture.shared_audio = std::make_shared<SharedAudioSource>(
                    true, options_.capture.speech_denoise);
                options_.capture.speech_denoise = false;
                options_.capture.speech_vad = false;
            }
            std::unique_ptr<SqliteTaskStore> task_store;
            if (!options_.task_store_path.empty())
            {
                task_store = std::make_unique<SqliteTaskStore>(options_.task_store_path);
            }
            auto backend = create_backend(options_);
            auto& media = backend.media;
            auto* recording = backend.recording;
            auto* streaming = backend.streaming;
            Controller controller(*media, 64, task_store.get());
#if RKROBOT_DDS_CONTROL
            std::unique_ptr<rkrobot::ddscontrol::Server> dds;
            if (options_.dds_enabled)
            {
                dds = std::make_unique<rkrobot::ddscontrol::Server>(options_.dds);
            }
#endif
            startup_.set_value();
            initialized = true;
            for (;;)
            {
                if (options_.capture.shared_audio)
                {
                    options_.capture.shared_audio->check();
                }
                controller.tick(Clock::now());
                const auto events = media->poll();
                for (const auto& event : events)
                {
                    controller.on_event(event);
                }
                if (!process_command_batch(controller, recording, streaming))
                {
                    return;
                }
#if RKROBOT_DDS_CONTROL
                if (dds)
                {
                    dds->poll(
                        [&](const rkrobot::ddscontrol::Message& message)
                        {
                            return dispatch_dds(controller, message, recording, streaming);
                        });
                }
#endif
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_for(lock,
                             std::chrono::milliseconds(5),
                             [this]
                             {
                                 return stopping_ || !queue_.empty();
                             });
            }
        }
        catch (...)
        {
            if (!initialized)
            {
                startup_.set_exception(std::current_exception());
            }
            else
            {
                failed_ = true;
                wake(notify_);
            }
        }
    }

  public:
    bool failed() const
    {
        return failed_.load();
    }

  private:
    int notify_;
    std::size_t capacity_;
    std::size_t outstanding_{0};
    ProgramOptions options_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stopping_{false};
    std::atomic<bool> failed_{false};
    std::deque<Work> queue_;
    std::deque<Response> replies_;
    std::promise<void> startup_;
    std::thread worker_;
};

struct Client
{
    explicit Client(int socket, unsigned user)
        : fd(socket),
          uid(user)
    {
    }

    Fd fd;
    unsigned uid;
    std::array<char, 4> header{};
    std::size_t header_used{0};
    std::size_t body_used{0};
    std::size_t expected{0};
    std::size_t inflight{0};
    std::string body;
    std::optional<Clock::time_point> frame_started;
    Clock::time_point last_write{Clock::now()};
    Clock::time_point last_activity{Clock::now()};
    std::deque<std::string> output;
    std::size_t output_offset{0};
    std::size_t allocated_output{0};
    bool eof{false};
};

using SocketPath = rkrobot::LocalSocketGuard;

class Server
{
  public:
    explicit Server(const ProgramOptions& options)
        : path_{options.socket_path},
          epoll_(epoll_create1(EPOLL_CLOEXEC)),
          notify_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)),
          timer_(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)),
          listener_(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)),
          worker_(checked(notify_.descriptor), options),
          timeout_(options.timeout),
          write_chunk_(options.write_chunk),
          backend_name_(backend_label(options))
    {
        require(epoll_.descriptor >= 0 && timer_.descriptor >= 0 && listener_.descriptor >= 0,
                "create reactor descriptors");
        const std::filesystem::path p(path_.path);
        require(p.is_absolute() && path_.path.size() < sizeof(sockaddr_un::sun_path)
                    && p.filename() != "." && p.filename() != "..",
                "invalid socket path");

        struct stat parent
        {
        }, existing{};

        require(lstat(p.parent_path().c_str(), &parent) == 0 && S_ISDIR(parent.st_mode)
                    && parent.st_uid == getuid() && (parent.st_mode & 0077) == 0,
                "socket parent must be owned private directory (0700)");
        require(lstat(path_.path.c_str(), &existing) != 0 && errno == ENOENT,
                "socket path already exists");
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path, path_.path.c_str(), path_.path.size() + 1);
        require(bind(listener_.descriptor, reinterpret_cast<sockaddr*>(&address), sizeof(address))
                    == 0,
                "bind");
        require(lstat(path_.path.c_str(), &existing) == 0, "stat bound socket");
        path_.device = existing.st_dev;
        path_.inode = existing.st_ino;
        path_.bound = true;
        require(chmod(path_.path.c_str(), 0600) == 0 && listen(listener_.descriptor, 8) == 0,
                "listen");
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        signal_.reset(new Fd(signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC)));
        require(signal_->descriptor >= 0, "signalfd");
        itimerspec timing{};
        timing.it_value.tv_nsec = 10000000;
        timing.it_interval = timing.it_value;
        require(timerfd_settime(timer_.descriptor, 0, &timing, nullptr) == 0, "timerfd_settime");
        add(listener_.descriptor, 1, EPOLLIN);
        add(notify_.descriptor, 2, EPOLLIN);
        add(timer_.descriptor, 3, EPOLLIN);
        add(signal_->descriptor, 4, EPOLLIN);
    }

    void run()
    {
        std::cout << "{\"ready\":true,\"backend\":\"" << backend_name_ << "\"}" << std::endl;
        std::array<epoll_event, 16> events{};
        bool running = true;
        while (running)
        {
            const int n =
                epoll_wait(epoll_.descriptor, events.data(), static_cast<int>(events.size()), -1);
            if (n < 0 && errno == EINTR)
            {
                continue;
            }
            require(n >= 0, "epoll_wait");
            for (int i = 0; i < n; ++i)
            {
                const auto id = events[i].data.u64;
                if (id == 1)
                {
                    accept_clients();
                }
                else if (id == 2)
                {
                    deliver();
                }
                else if (id == 3)
                {
                    drain_counter(timer_.descriptor);
                    expire();
                }
                else if (id == 4)
                {
                    running = false;
                    break;
                }
                else
                {
                    service(id, events[i].events);
                }
            }
            if (worker_.failed())
            {
                throw std::runtime_error("control worker failed");
            }
        }
        clients_.clear();
        std::cout << "{\"stopped\":true,\"busy_replies\":" << busy_
                  << ",\"frame_timeouts\":" << frame_timeouts_
                  << ",\"write_timeouts\":" << write_timeouts_
                  << ",\"quota_disconnects\":" << quota_disconnects_
                  << ",\"fragmented_frame_sends\":" << partial_writes_ << "}" << std::endl;
    }

  private:
    static int checked(int fd)
    {
        require(fd >= 0, "eventfd");
        return fd;
    }

    void add(int fd, std::uint64_t id, std::uint32_t flags)
    {
        epoll_event event{};
        event.data.u64 = id;
        event.events = flags;
        require(epoll_ctl(epoll_.descriptor, EPOLL_CTL_ADD, fd, &event) == 0, "epoll add");
    }

    bool update(std::uint64_t id)
    {
        auto it = clients_.find(id);
        if (it == clients_.end())
        {
            return false;
        }
        auto& c = *it->second;
        epoll_event e{};
        e.data.u64 = id;
        e.events = c.eof ? 0 : (EPOLLIN | EPOLLRDHUP);
        if (!c.output.empty())
        {
            e.events |= EPOLLOUT;
        }
        if (epoll_ctl(epoll_.descriptor, EPOLL_CTL_MOD, c.fd.descriptor, &e) != 0)
        {
            close_client(id);
            return false;
        }
        return true;
    }

    void close_client(std::uint64_t id)
    {
        auto it = clients_.find(id);
        if (it != clients_.end())
        {
            epoll_ctl(epoll_.descriptor, EPOLL_CTL_DEL, it->second->fd.descriptor, nullptr);
            clients_.erase(it);
        }
    }

    void accept_clients()
    {
        for (unsigned n = 0; n < 8; ++n)
        {
            Fd fd(accept4(listener_.descriptor, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
            if (fd.descriptor < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                {
                    break;
                }
                throw std::runtime_error("accept failed");
            }
            ucred peer{};
            socklen_t length = sizeof(peer);
            if (clients_.size() >= 8
                || getsockopt(fd.descriptor, SOL_SOCKET, SO_PEERCRED, &peer, &length) != 0
                || peer.uid != getuid())
            {
                continue;
            }
            // Small kernel send buffer also makes application backpressure visible early.
            const int bytes = 8192;
            require(setsockopt(fd.descriptor, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)) == 0,
                    "send buffer");
            const auto id = next_connection_++;
            clients_.emplace(id, std::make_unique<Client>(fd.descriptor, peer.uid));
            fd.descriptor = -1;
            add(clients_.at(id)->fd.descriptor, id, EPOLLIN | EPOLLRDHUP);
        }
    }

    bool output(std::uint64_t id, const std::string& payload)
    {
        auto it = clients_.find(id);
        if (it == clients_.end())
        {
            return false;
        }
        auto& c = *it->second;
        if (payload.size() > 4096 || c.allocated_output + payload.size() + 4 > 128 * 1024)
        {
            ++quota_disconnects_;
            close_client(id);
            return false;
        }
        std::string frame(4, '\0');
        const auto length = htonl(static_cast<std::uint32_t>(payload.size()));
        std::memcpy(frame.data(), &length, 4);
        frame += payload;
        if (c.output.empty())
        {
            c.last_write = Clock::now();
        }
        c.allocated_output += frame.size();
        c.output.push_back(std::move(frame));
        return update(id);
    }

    bool receive(std::uint64_t id)
    {
        auto it = clients_.find(id);
        if (it == clients_.end())
        {
            return false;
        }
        auto& c = *it->second;
        std::size_t budget = 65540;
        unsigned frames = 0;
        while (budget && frames < 8 && !c.eof)
        {
            const bool header = c.header_used < 4;
            char* ptr = header ? c.header.data() + c.header_used : c.body.data() + c.body_used;
            const auto needed = header ? 4 - c.header_used : c.expected - c.body_used;
            const auto size = std::min(needed, budget);
            const auto count = recv(c.fd.descriptor, ptr, size, 0);
            if (count < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                {
                    break;
                }
                close_client(id);
                return false;
            }
            if (count == 0)
            {
                c.eof = true;
                if (c.frame_started)
                {
                    close_client(id);
                    return false;
                }
                break;
            }
            if (!c.frame_started)
            {
                c.frame_started = Clock::now();
            }
            c.last_activity = Clock::now();
            budget -= static_cast<std::size_t>(count);
            if (header)
            {
                c.header_used += static_cast<std::size_t>(count);
                if (c.header_used == 4)
                {
                    std::uint32_t length;
                    std::memcpy(&length, c.header.data(), 4);
                    c.expected = ntohl(length);
                    if (!c.expected || c.expected > ipc::max_payload)
                    {
                        close_client(id);
                        return false;
                    }
                    c.body.resize(c.expected);
                }
                continue;
            }
            c.body_used += static_cast<std::size_t>(count);
            if (c.body_used != c.expected)
            {
                continue;
            }
            const auto received = Clock::now();
            std::optional<ipc::Command> command;
            try
            {
                command = ipc::decode(c.body);
            }
            catch (const std::invalid_argument&)
            {
                if (!output(id, ipc::rejection("", "InvalidArgument")))
                {
                    return false;
                }
            }
            c.header_used = 0;
            c.body_used = 0;
            c.expected = 0;
            c.body.clear();
            c.frame_started.reset();
            ++frames;
            if (command)
            {
                const auto request_id = command->request_id;
                if (c.inflight >= 8 || !worker_.submit({id, std::move(*command), c.uid, received}))
                {
                    ++busy_;
                    if (!output(id, ipc::rejection(request_id, "Busy")))
                    {
                        return false;
                    }
                }
                else
                {
                    ++c.inflight;
                }
            }
        }
        return true;
    }

    void flush(std::uint64_t id)
    {
        auto it = clients_.find(id);
        if (it == clients_.end())
        {
            return;
        }
        auto& c = *it->second;
        std::size_t budget = 16384;
        while (budget && !c.output.empty())
        {
            auto& frame = c.output.front();
            const auto remaining = frame.size() - c.output_offset;
            const auto count = send(c.fd.descriptor,
                                    frame.data() + c.output_offset,
                                    std::min({remaining, budget, write_chunk_}),
                                    MSG_NOSIGNAL);
            if (count < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                {
                    break;
                }
                close_client(id);
                return;
            }
            if (!count)
            {
                break;
            }
            if (static_cast<std::size_t>(count) < remaining)
            {
                ++partial_writes_;
            }
            c.output_offset += static_cast<std::size_t>(count);
            budget -= static_cast<std::size_t>(count);
            c.last_write = c.last_activity = Clock::now();
            if (c.output_offset == frame.size())
            {
                c.allocated_output -= frame.size();
                c.output.pop_front();
                c.output_offset = 0;
            }
        }
        if (c.eof && c.inflight == 0 && c.output.empty())
        {
            close_client(id);
        }
        else
        {
            update(id);
        }
    }

    void service(std::uint64_t id, std::uint32_t flags)
    {
        if (!clients_.count(id))
        {
            return;
        }
        if (flags & EPOLLERR)
        {
            close_client(id);
            return;
        }
        if ((flags & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) && !receive(id))
        {
            return;
        }
        flush(id);
        if (flags & EPOLLHUP)
        {
            close_client(id);
        }
    }

    void deliver()
    {
        drain_counter(notify_.descriptor);
        for (auto& response : worker_.take())
        {
            auto it = clients_.find(response.connection);
            if (it == clients_.end())
            {
                continue;
            }
            --it->second->inflight;
            if (output(response.connection, response.payload))
            {
                flush(response.connection);
            }
        }
    }

    void expire()
    {
        const auto now = Clock::now();
        std::vector<std::uint64_t> expired;
        for (const auto& entry : clients_)
        {
            const auto& c = *entry.second;
            if (c.frame_started && now - *c.frame_started >= timeout_)
            {
                ++frame_timeouts_;
                expired.push_back(entry.first);
            }
            else if (!c.output.empty() && now - c.last_write >= timeout_)
            {
                ++write_timeouts_;
                expired.push_back(entry.first);
            }
            else if (now - c.last_activity >= std::chrono::seconds(30))
            {
                expired.push_back(entry.first);
            }
        }
        for (auto id : expired)
        {
            close_client(id);
        }
    }

    SocketPath path_;
    Fd epoll_;
    Fd notify_;
    Fd timer_;
    Fd listener_;
    ControlWorker worker_;
    std::chrono::milliseconds timeout_;
    std::size_t write_chunk_;
    std::string backend_name_;
    std::unique_ptr<Fd> signal_;
    std::map<std::uint64_t, std::unique_ptr<Client>> clients_;
    std::uint64_t next_connection_{16}, busy_{0}, frame_timeouts_{0}, write_timeouts_{0},
        quota_disconnects_{0}, partial_writes_{0};
};

unsigned parse_number(const char* text, unsigned min, unsigned max)
{
    const std::string s(text);
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("invalid number");
    }
    const auto n = std::stoul(s);
    if (n < min || n > max)
    {
        throw std::invalid_argument("number out of range");
    }
    return static_cast<unsigned>(n);
}

void print_usage()
{
    std::cout << "rk3576 --socket /private/dir/control.sock [--backend "
                 "simulation|recording|k7-recording|publish|pull|k7-publish|k7-pull] [--stream-url "
                 "URL] [--artifact-dir /private/artifacts] [--speech-denoise on|off] [--speech-vad "
                 "on|off] "
                 "[--shared-audio on|off] "
                 "[--command-capacity 1..64] "
                 "[--io-timeout-ms 100..10000] "
                 "[--write-chunk-bytes 1..16384]\nHost sources and software encoders "
                 "for recording; k7-recording requires an explicit K7 build. Directories must be "
                 "private.\n";
    std::cout << "Optional durable task journal: --task-store /private/tasks.sqlite. "
                 "Storage failure stops the task owner; restart never replays active tasks.\n";
#if RKROBOT_DDS_CONTROL
    std::cout << "DDS is opt-in: --dds-key-file FILE [--dds-domain 0..100] "
                 "[--dds-service NAME] [--dds-address IPv4] [--dds-peer IPv4]. "
                 "Key: owned regular 0600 file containing 32 random bytes.\n";
#endif
}

void validate_backend_options(ProgramOptions& options)
{
    const bool recorder = options.backend == "recording" || options.backend == "k7-recording";
    options.streaming = options.backend == "publish" || options.backend == "pull"
                        || options.backend == "k7-publish" || options.backend == "k7-pull";
    if ((!recorder && !options.streaming && options.backend != "simulation")
        || (recorder && options.artifact_dir.empty())
        || (!recorder && !options.artifact_dir.empty())
        || (options.streaming != !options.stream_url.empty()))
    {
        throw std::invalid_argument("invalid backend/output configuration");
    }
    if (options.backend.compare(0, 3, "k7-") == 0)
    {
        options.capture.input = RecordingInput::K7Imx415;
    }
    else if (options.capture.camera_device != CaptureSettings{}.camera_device)
    {
        throw std::invalid_argument("camera device option requires K7 backend");
    }
    if (options.streaming)
    {
        if (options.backend == "pull" || options.backend == "k7-pull")
        {
            options.direction = StreamDirection::Pull;
        }
        validate_stream_options(stream_options(options));
    }
    if (options.local_playback && !options.streaming)
    {
        throw std::invalid_argument("local playback requires streaming backend");
    }
    if ((options.capture.speech_denoise || options.capture.speech_vad) && !recorder
        && !(options.streaming && options.direction == StreamDirection::Publish))
    {
        throw std::invalid_argument("speech denoising requires recording or publish backend");
    }
    if (options.shared_audio && (options.backend != "k7-recording" || !options.capture.speech_vad))
    {
        throw std::invalid_argument("shared audio requires k7-recording and speech VAD");
    }
    validate_capture_settings(options.capture);
}

ProgramOptions parse_options(int argc, char** argv)
{
    ProgramOptions options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string option(argv[i]);
        if (option == "--help")
        {
            options.show_help = true;
            return options;
        }
        if (i + 1 >= argc)
        {
            throw std::invalid_argument("missing option value");
        }
        if (option == "--socket")
        {
            options.socket_path = argv[++i];
        }
        else if (option == "--task-store")
        {
            options.task_store_path = argv[++i];
        }
        else if (option == "--backend")
        {
            options.backend = argv[++i];
        }
#if RKROBOT_DDS_CONTROL
        else if (option == "--dds-key-file")
        {
            options.dds.key_file = argv[++i];
            options.dds_enabled = true;
        }
        else if (option == "--dds-domain")
        {
            options.dds.domain = parse_number(argv[++i], 0, 100);
        }
        else if (option == "--dds-service")
        {
            options.dds.service = argv[++i];
        }
        else if (option == "--dds-address")
        {
            options.dds.address = argv[++i];
        }
        else if (option == "--dds-peer")
        {
            options.dds.peer = argv[++i];
        }
#endif
        else if (option == "--stream-url")
        {
            options.stream_url = argv[++i];
        }
        else if (option == "--shared-audio")
        {
            const std::string value(argv[++i]);
            if (value != "on" && value != "off")
            {
                throw std::invalid_argument("shared audio must be on or off");
            }
            options.shared_audio = value == "on";
        }
        else if (option == "--speech-vad")
        {
            const std::string value(argv[++i]);
            if (value != "on" && value != "off")
            {
                throw std::invalid_argument("speech VAD must be on or off");
            }
            options.capture.speech_vad = value == "on";
        }
        else if (option == "--speech-denoise")
        {
            const std::string value(argv[++i]);
            if (value != "on" && value != "off")
            {
                throw std::invalid_argument("speech denoise must be on or off");
            }
            options.capture.speech_denoise = value == "on";
        }
        else if (option == "--local-playback")
        {
            const std::string value(argv[++i]);
            if (value != "on" && value != "off")
            {
                throw std::invalid_argument("local playback must be on or off");
            }
            options.local_playback = value == "on";
        }
        else if (option == "--camera-device")
        {
            options.capture.camera_device = argv[++i];
        }
        else if (option == "--artifact-dir")
        {
            options.artifact_dir = argv[++i];
        }
        else if (option == "--command-capacity")
        {
            options.capacity = parse_number(argv[++i], 1, 64);
        }
        else if (option == "--io-timeout-ms")
        {
            options.timeout = parse_number(argv[++i], 100, 10000);
        }
        else if (option == "--write-chunk-bytes")
        {
            options.write_chunk = parse_number(argv[++i], 1, 16384);
        }
        else
        {
            throw std::invalid_argument("unknown option");
        }
    }
    if (options.socket_path.empty())
    {
        throw std::invalid_argument("--socket is required");
    }
    validate_backend_options(options);
    return options;
}

void block_shutdown_signals()
{
    // 在创建媒体线程前屏蔽退出信号，后续统一由 signalfd 接收。
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    if (pthread_sigmask(SIG_BLOCK, &mask, nullptr) != 0)
    {
        throw std::runtime_error("signal mask");
    }
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const auto options = parse_options(argc, argv);
        if (options.show_help)
        {
            print_usage();
            return 0;
        }
        block_shutdown_signals();
        umask(0077);
        Server server(options);
        server.run();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
