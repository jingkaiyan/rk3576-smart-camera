#include "media_control.hpp"
#include <fstream>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace rkrobot
{
const char* name(TaskKind kind)
{
    switch (kind)
    {
    case TaskKind::Media:
        return "media";
    case TaskKind::Snapshot:
        return "snapshot";
    case TaskKind::Recording:
        return "recording";
    case TaskKind::Publishing:
        return "publishing";
    }
    return "unknown";
}

bool terminal(State state)
{
    return state == State::Completed || state == State::Cancelled || state == State::Failed
           || state == State::Interrupted;
}

const char* name(State state)
{
    switch (state)
    {
    case State::Accepted:
        return "Accepted";
    case State::Preparing:
        return "Preparing";
    case State::Running:
        return "Running";
    case State::Finalizing:
        return "Finalizing";
    case State::Cancelling:
        return "Cancelling";
    case State::Completed:
        return "Completed";
    case State::Cancelled:
        return "Cancelled";
    case State::Failed:
        return "Failed";
    case State::Interrupted:
        return "Interrupted";
    }
    return "Unknown";
}

Controller::Controller(IMediaPort& m, std::size_t capacity, ITaskStore* store)
    : media_(m),
      owner_(std::this_thread::get_id()),
      capacity_(capacity),
      store_(store)
{
    std::ifstream input("/proc/sys/kernel/random/uuid");
    if (!(input >> epoch_) || epoch_.size() != 36)
    {
        throw std::runtime_error("runtime UUID unavailable");
    }
    if (!capacity_)
    {
        throw std::invalid_argument("zero task capacity");
    }
    if (store_)
    {
        for (auto task : store_->load(capacity_))
        {
            if (!valid(task.request) || task.operation.task == 0
                || task.operation.task >= static_cast<std::uint64_t>(INT64_MAX)
                || task.operation.epoch.size() != 36 || !task.operation.generation
                || tasks_.count(task.operation.task)
                || keys_.count({task.request.caller, task.request.request}))
            {
                throw TaskStoreError("invalid persisted task identity");
            }
            if (!terminal(task.state))
            {
                task.state = State::Interrupted;
                task.error = Error::Interrupted;
                task.detail = "restart interrupted task; prior side effects may have completed";
                store_->save(task);
            }
            task.lease_deadline.reset(); // Never restore another process's steady_clock.
            next_ = std::max(next_, task.operation.task + 1);
            keys_.emplace(std::make_pair(task.request.caller, task.request.request),
                          task.operation.task);
            tasks_.emplace(task.operation.task, std::move(task));
        }
    }
}

void Controller::check_owner() const
{
    if (std::this_thread::get_id() != owner_)
    {
        throw std::logic_error("wrong control thread");
    }
}

bool Controller::valid(const Spec& spec)
{
    return spec.video_buffers >= 1 && spec.video_buffers <= 1800 && spec.audio_buffers >= 1
           && spec.audio_buffers <= 3000
           && (spec.duration_ms == 0 || (spec.duration_ms >= 500 && spec.duration_ms <= 20000));
}

bool Controller::valid(const Request& request)
{
    const bool gui = request.kind >= TaskKind::Snapshot && request.kind <= TaskKind::Publishing;
    const bool token = request.configuration_token.size() == 64
                       && std::all_of(request.configuration_token.begin(),
                                      request.configuration_token.end(),
                                      [](char c)
                                      {
                                          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                                      });
    if (gui ? (!token || !(request.spec == Spec{}))
            : (request.kind != TaskKind::Media || !request.configuration_token.empty()))
    {
        return false;
    }
    return !request.caller.empty() && request.caller.size() <= 64
           && request.caller.find('\0') == std::string::npos && !request.request.empty()
           && request.request.size() <= 64 && request.request.find('\0') == std::string::npos
           && (request.ttl_ms > 0 || gui) && request.ttl_ms <= 30000 && valid(request.spec)
           && (request.lease_ms == 0
               || (request.lease_ms >= 100 && request.lease_ms <= 5000
                   && (request.ttl_ms == 0 || request.lease_ms <= request.ttl_ms)));
}

void Controller::commit(Task& current, Task updated)
{
    if (store_)
    {
        store_->save(updated);
    }
    current = std::move(updated);
}

void Controller::expire(Task& task, Error error)
{
    auto updated = task;
    updated.error = error;
    updated.state = task.state == State::Accepted ? State::Failed : State::Cancelling;
    commit(task, std::move(updated));
    if (task.state == State::Cancelling)
    {
        media_.cancel(task.operation);
    }
}

bool Controller::active() const
{
    for (const auto& entry : tasks_)
    {
        if (!terminal(entry.second.state))
        {
            return true;
        }
    }
    return false;
}

Receipt Controller::submit(const Request& request, Clock::time_point now)
{
    check_owner();
    if (!valid(request))
    {
        return {Error::InvalidArgument, 0, false};
    }
    auto found = keys_.find({request.caller, request.request});
    if (found != keys_.end())
    {
        const auto& old = tasks_.at(found->second).request;
        if (!(old.spec == request.spec) || old.ttl_ms != request.ttl_ms
            || old.lease_ms != request.lease_ms || old.kind != request.kind
            || old.configuration_token != request.configuration_token)
        {
            return {Error::Conflict, 0, false};
        }
        return {Error::None, found->second, true};
    }
    if (!media_.supports_request(request))
    {
        return {Error::InvalidArgument, 0, false};
    }
    const auto admission = media_.admission_error(request);
    if (admission != Error::None)
    {
        return {admission, 0, false};
    }
    // Parallel work is opt-in and must be compatible in both directions.
    for (const auto& entry : tasks_)
    {
        if (!terminal(entry.second.state)
            && (!media_.allows_parallel(entry.second.request, request)
                || !media_.allows_parallel(request, entry.second.request)))
        {
            return {Error::Busy, 0, false};
        }
    }
    // Terminal history is bounded and never silently evicted.
    if (tasks_.size() >= capacity_ || next_ >= static_cast<std::uint64_t>(INT64_MAX))
    {
        return {Error::Busy, 0, false};
    }
    const auto id = next_;
    Task task{{epoch_, id, id},
              request,
              request.ttl_ms ? now + std::chrono::milliseconds(request.ttl_ms)
                             : Clock::time_point::max(),
              State::Accepted,
              Error::None,
              {}};
    if (request.lease_ms)
    {
        task.lease_deadline =
            std::min(task.deadline, now + std::chrono::milliseconds(request.lease_ms));
    }
    const auto key = std::make_pair(request.caller, request.request);
    try
    {
        tasks_.emplace(id, std::move(task));
        keys_.emplace(key, id);
        if (store_)
        {
            store_->save(tasks_.at(id));
        }
    }
    catch (...)
    {
        keys_.erase(key);
        tasks_.erase(id);
        throw;
    }
    ++next_;
    return {Error::None, id, false};
}

void Controller::tick(Clock::time_point now)
{
    check_owner();
    for (auto& entry : tasks_)
    {
        auto& task = entry.second;
        if (terminal(task.state))
        {
            continue;
        }
        if (task.state == State::Cancelling)
        {
            continue;
        }
        if (now >= task.deadline)
        {
            expire(task, Error::Deadline);
            continue;
        }
        if (task.lease_deadline && now >= *task.lease_deadline)
        {
            expire(task, Error::LeaseExpired);
            continue;
        }
        if (task.state == State::Accepted)
        {
            auto preparing = task;
            preparing.state = State::Preparing;
            commit(task, std::move(preparing)); // Durable start intent before side effects.
            if (!media_.start_request(task.operation, task.request))
            {
                auto failed = task;
                failed.state = State::Failed;
                failed.error = Error::Backend;
                failed.detail = "media start rejected";
                commit(task, std::move(failed));
            }
        }
    }
}

bool Controller::cancel(std::uint64_t id, const std::string& caller)
{
    check_owner();
    auto it = tasks_.find(id);
    if (it == tasks_.end() || it->second.request.caller != caller)
    {
        return false;
    }
    auto& task = it->second;
    if (terminal(task.state))
    {
        return false;
    }
    if (task.state == State::Accepted)
    {
        auto updated = task;
        updated.state = State::Cancelled;
        commit(task, std::move(updated));
    }
    else if (task.state != State::Cancelling)
    {
        auto updated = task;
        updated.state = State::Cancelling;
        commit(task, std::move(updated));
        media_.cancel(task.operation);
    }
    return true;
}

Receipt Controller::renew(std::uint64_t id,
                          const std::string& caller,
                          std::uint64_t sequence,
                          Clock::time_point now)
{
    check_owner();
    auto found = tasks_.find(id);
    if (found == tasks_.end() || found->second.request.caller != caller)
    {
        return {Error::NotFound, id, false};
    }
    auto& task = found->second;
    if (terminal(task.state))
    {
        return {Error::AlreadyFinal, id, false};
    }
    if (!task.lease_deadline || sequence == 0 || sequence > static_cast<std::uint64_t>(INT64_MAX))
    {
        return {Error::InvalidArgument, id, false};
    }
    if (task.state == State::Cancelling)
    {
        return {Error::Busy, id, false};
    }
    if (now >= task.deadline || now >= *task.lease_deadline)
    {
        const auto error = now >= task.deadline ? Error::Deadline : Error::LeaseExpired;
        expire(task, error);
        return {error, id, false};
    }
    if (sequence == task.lease_sequence)
    {
        return {Error::None, id, true}; // A retransmission never extends the lease.
    }
    if (sequence != task.lease_sequence + 1)
    {
        return {Error::StaleLease, id, false};
    }
    auto updated = task;
    updated.lease_sequence = sequence;
    updated.lease_deadline =
        std::min(task.deadline, now + std::chrono::milliseconds(task.request.lease_ms));
    commit(task, std::move(updated));
    return {Error::None, id, false};
}

void Controller::on_event(const Event& event)
{
    check_owner();
    auto found = tasks_.find(event.operation.task);
    if (found == tasks_.end())
    {
        return;
    }
    auto& task = found->second;
    if (!(task.operation == event.operation) || terminal(task.state)
        || task.state == State::Accepted)
    {
        return;
    }
    if (event.kind == EventKind::Started)
    {
        if (task.state == State::Preparing)
        {
            auto updated = task;
            updated.state = State::Running;
            commit(task, std::move(updated));
        }
        return;
    }
    if (event.kind == EventKind::Finalizing)
    {
        if (task.state == State::Running || task.state == State::Preparing)
        {
            auto updated = task;
            updated.state = State::Finalizing;
            commit(task, std::move(updated));
        }
        return;
    }
    // Every terminal backend event promises pipeline NULL and worker cleanup complete.
    auto updated = task;
    updated.detail = event.detail.substr(0, 4096);
    if (event.kind == EventKind::Completed && event.committed)
    {
        // A late cancel cannot roll back an artifact whose irreversible publication won.
        updated.state = State::Completed;
        updated.error = Error::None;
        updated.artifact = event.artifact;
    }
    else if (event.kind == EventKind::Failed)
    {
        updated.state = State::Failed;
        if (updated.error == Error::None)
        {
            updated.error = Error::Backend;
        }
    }
    else if (task.state == State::Cancelling)
    {
        updated.state = task.error == Error::None ? State::Cancelled : State::Failed;
    }
    else if (event.kind == EventKind::Completed)
    {
        updated.state = State::Completed;
    }
    else
    {
        updated.state = State::Failed;
        updated.error = Error::Backend;
    }
    commit(task, std::move(updated));
}

const Task* Controller::get(std::uint64_t id) const
{
    check_owner();
    auto found = tasks_.find(id);
    return found == tasks_.end() ? nullptr : &found->second;
}

const Task* Controller::find(const std::string& caller, const std::string& request) const
{
    check_owner();
    const auto item = keys_.find({caller, request});
    return item == keys_.end() ? nullptr : get(item->second);
}

Error Controller::configure(std::uint64_t revision, const Spec& spec)
{
    check_owner();
    if (!valid(spec) || !media_.supports_spec(spec))
    {
        return Error::InvalidArgument;
    }
    if (revision != revision_)
    {
        return Error::StaleRevision;
    }
    if (active())
    {
        return Error::Busy;
    }
    effective_ = spec;
    ++revision_;
    return Error::None;
}

Spec Controller::configuration() const
{
    check_owner();
    return effective_;
}
} // namespace rkrobot
