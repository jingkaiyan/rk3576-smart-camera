#pragma once
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace rkrobot
{
using Clock = std::chrono::steady_clock;
enum class State
{
    Accepted,
    Preparing,
    Running,
    Finalizing,
    Cancelling,
    Completed,
    Cancelled,
    Failed,
    Interrupted
};
enum class Error
{
    None,
    InvalidArgument,
    Conflict,
    Busy,
    StaleRevision,
    Deadline,
    Backend,
    LeaseExpired,
    Interrupted,
    NotFound,
    AlreadyFinal,
    StaleLease
};
enum class EventKind
{
    Started,
    Finalizing,
    Completed,
    Stopped,
    Failed
};

// 主机任务使用有限帧数；设备任务使用 duration_ms，两种参数不混用。
struct Spec
{
    unsigned video_buffers{15};
    unsigned audio_buffers{24};
    unsigned duration_ms{0};

    bool operator==(const Spec& s) const
    {
        return video_buffers == s.video_buffers && audio_buffers == s.audio_buffers
               && duration_ms == s.duration_ms;
    }
};

// epoch + task + generation 一起标识操作，过期事件不能修改新任务。
struct Operation
{
    std::string epoch;
    std::uint64_t task{};
    std::uint64_t generation{};

    bool operator==(const Operation& o) const
    {
        return epoch == o.epoch && task == o.task && generation == o.generation;
    }
};

struct Event
{
    Operation operation;
    EventKind kind;
    std::string detail;
    bool committed{false};
    std::string artifact{};
};

enum class TaskKind
{
    Media,
    Snapshot,
    Recording,
    Publishing
};

const char* name(TaskKind);

struct Request
{
    std::string caller;
    std::string request;
    unsigned ttl_ms{5000};
    Spec spec;
    unsigned lease_ms{0}; // Zero retains the legacy, unleased operation contract.
    TaskKind kind{TaskKind::Media};
    std::string configuration_token{}; // SHA-256 of effective immutable GUI configuration.
};

struct Task
{
    Operation operation;
    Request request;
    Clock::time_point deadline;
    State state{State::Accepted};
    Error error{Error::None};
    std::string detail;
    std::string artifact{};
    std::optional<Clock::time_point> lease_deadline{};
    std::uint64_t lease_sequence{0};
};

struct Receipt
{
    Error error;
    std::uint64_t task;
    bool replay;
};

class TaskStoreError : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

// Admission/start barriers must be durable before returning. This is not the
// best-effort diagnostic EventJournal. The store and controller share one owner.
class ITaskStore
{
  public:
    virtual ~ITaskStore() = default;
    virtual std::vector<Task> load(std::size_t capacity) = 0;
    virtual void save(const Task& task) = 0;
};

class IMediaPort
{
  public:
    virtual ~IMediaPort() = default;

    // Called only by the control owner. No synchronous callbacks into Controller.
    virtual bool supports_spec(const Spec& spec) const
    {
        return spec.duration_ms == 0;
    }

    virtual bool supports_request(const Request& request) const
    {
        return request.kind == TaskKind::Media && supports_spec(request.spec);
    }

    virtual Error admission_error(const Request&) const
    {
        return Error::None;
    }

    virtual bool allows_parallel(const Request&, const Request&) const
    {
        return false;
    }

    virtual bool start_request(const Operation& operation, const Request& request)
    {
        return request.kind == TaskKind::Media && start(operation, request.spec);
    }

    virtual std::vector<Event> poll()
    {
        return {};
    }

    virtual bool start(const Operation&, const Spec&) = 0;
    virtual void cancel(const Operation&) = 0;
};

class Controller
{
  public:
    explicit Controller(IMediaPort&, std::size_t capacity = 64, ITaskStore* store = nullptr);
    Receipt submit(const Request&, Clock::time_point);
    bool cancel(std::uint64_t, const std::string& caller);
    Receipt
    renew(std::uint64_t, const std::string& caller, std::uint64_t sequence, Clock::time_point now);
    void tick(Clock::time_point);
    void on_event(const Event&);
    const Task* get(std::uint64_t) const;
    const Task* find(const std::string& caller, const std::string& request) const;
    Error configure(std::uint64_t expected_revision, const Spec&);
    Spec configuration() const;

    std::uint64_t configuration_revision() const
    {
        return revision_;
    }

    const std::string& epoch() const
    {
        return epoch_;
    }

  private:
    void check_owner() const;
    bool active() const;
    static bool valid(const Spec&);
    static bool valid(const Request&);
    void commit(Task& current, Task updated);
    void expire(Task& task, Error error);
    IMediaPort& media_;
    std::thread::id owner_;
    std::size_t capacity_;
    std::string epoch_;
    std::uint64_t next_{1};
    std::uint64_t revision_{0};
    Spec effective_;
    std::map<std::uint64_t, Task> tasks_;
    std::map<std::pair<std::string, std::string>, std::uint64_t> keys_;
    ITaskStore* store_;
};

bool terminal(State);
const char* name(State);
} // namespace rkrobot
