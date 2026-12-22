#include "publish_recovery.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace rkrobot
{
RecoveringPublish::RecoveringPublish(StreamOptions options,
                                     Factory factory,
                                     PublishRetrySettings settings,
                                     Now now)
    : options_(std::move(options)),
      factory_(std::move(factory)),
      settings_(settings),
      now_(std::move(now))
{
    validate_stream_options(options_);
    if (options_.direction != StreamDirection::Publish || !options_.continuous || !factory_ || !now_
        || settings_.max_retries > 5 || settings_.first_delay_ms < 100
        || settings_.max_delay_ms < settings_.first_delay_ms || settings_.max_delay_ms > 10000
        || settings_.recovery_budget_ms < 1000 || settings_.recovery_budget_ms > 60000)
    {
        throw std::invalid_argument("invalid continuous publish recovery configuration");
    }
}

RecoveringPublish::~RecoveringPublish()
{
    if (backend_)
    {
        backend_->cancel(attempt_);
    }
    // Backend destruction joins its worker before shared sources are released.
}

void RecoveringPublish::check_owner() const
{
    if (owner_ != std::this_thread::get_id())
    {
        throw std::logic_error("wrong publish recovery control thread");
    }
}

bool RecoveringPublish::supports_spec(const Spec& spec) const
{
    return spec == Spec{};
}

void RecoveringPublish::finish(EventKind kind, const char* detail)
{
    backend_.reset();
    recovery_.active = false;
    recovery_.phase = kind == EventKind::Stopped ? "Stopped" : "Failed";
    last_.phase = recovery_.phase;
    last_.detail = detail;
    pending_.push_back({operation_, kind, detail});
}

void RecoveringPublish::begin_attempt()
{
    if (next_generation_ == std::numeric_limits<std::uint64_t>::max())
    {
        finish(EventKind::Failed, "publish generation exhausted");
        return;
    }
    attempt_ = operation_;
    attempt_.generation = ++next_generation_;
    recovery_.attempt_generation = attempt_.generation;
    ++recovery_.attempts;
    recovery_.phase = "Starting";
    last_ = {};
    last_.operation = operation_;
    try
    {
        backend_ = factory_(options_);
        if (!backend_ || !backend_->start(attempt_, Spec{}))
        {
            finish(EventKind::Failed, "publish attempt rejected");
        }
    }
    catch (const std::exception&)
    {
        // Factory exceptions can contain endpoint credentials; never forward them.
        finish(EventKind::Failed, "publish attempt construction failed");
    }
}

bool RecoveringPublish::start(const Operation& operation, const Spec& spec)
{
    check_owner();
    if (recovery_.active || !pending_.empty() || !supports_spec(spec))
    {
        return false;
    }
    operation_ = operation;
    recovery_ = {};
    recovery_.active = true;
    cancelled_ = budget_expired_ = started_emitted_ = false;
    recovery_began_.reset();
    begin_attempt();
    return true; // Immediate construction failure is delivered as one terminal event.
}

void RecoveringPublish::cancel(const Operation& operation)
{
    check_owner();
    if (!recovery_.active || !(operation == operation_))
    {
        return;
    }
    cancelled_ = true;
    recovery_.phase = "Stopping";
    if (backend_)
    {
        backend_->cancel(attempt_);
    }
    else
    {
        finish(EventKind::Stopped, "publish cancelled during recovery wait");
    }
}

bool RecoveringPublish::retryable(const Event& event) const
{
    if (event.kind != EventKind::Failed)
    {
        return false;
    }
    const auto& error = last_.last_error;
    if (error.factory == "appsrc" && error.domain == "resource"
        && (error.reason == MediaFailureReason::EncodedConsumerQueueLimit
            || error.reason == MediaFailureReason::PcmConsumerQueueLimit
            || error.reason == MediaFailureReason::RawConsumerQueueLimit))
    {
        return true;
    }
    if (error.factory == "srtsink")
    {
        return error.domain == "resource";
    }
    // Locally generated supervisor errors are exact fixed strings, not library text matching.
    return error.factory.empty()
           && (event.detail == "stream startup progress deadline exceeded"
               || event.detail == "media progress stalled"
               || event.detail
                      == "network backpressure limit reached; restart at fresh keyframe required");
}

void RecoveringPublish::failed_attempt(const Event& event)
{
    recovery_.last_failure = last_.last_error;
    if (!retryable(event))
    {
        finish(EventKind::Failed, "publish failed without a retryable transport diagnostic");
        return;
    }
    const auto now = now_();
    if (!recovery_began_)
    {
        recovery_began_ = now;
    }
    if (recovery_.retries >= settings_.max_retries
        || now - *recovery_began_ >= std::chrono::milliseconds(settings_.recovery_budget_ms))
    {
        finish(EventKind::Failed, "publish recovery budget exhausted");
        return;
    }
    const auto delay =
        std::min(settings_.max_delay_ms, settings_.first_delay_ms * (1u << recovery_.retries));
    ++recovery_.retries;
    retry_at_ = now + std::chrono::milliseconds(delay);
    backend_.reset(); // Old terminal is delivered only after its pipeline reached NULL.
    recovery_.phase = "Recovering";
    last_.detail = "transport failed; bounded fresh-pipeline retry scheduled";
}

std::vector<Event> RecoveringPublish::poll()
{
    check_owner();
    if (recovery_.active)
    {
        const auto now = now_();
        if (recovery_began_
            && now - *recovery_began_ >= std::chrono::milliseconds(settings_.recovery_budget_ms))
        {
            budget_expired_ = true;
            if (backend_)
            {
                recovery_.phase = "Stopping";
                backend_->cancel(attempt_);
            }
            else
            {
                finish(EventKind::Failed, "publish recovery deadline exceeded");
            }
        }
        if (backend_)
        {
            auto events = backend_->poll();
            last_ = backend_->snapshot();
            last_.operation = operation_;
            for (const auto& event : events)
            {
                if (!(event.operation == attempt_))
                {
                    ++recovery_.ignored_events;
                    continue;
                }
                if (event.kind == EventKind::Started)
                {
                    if (cancelled_ || budget_expired_)
                    {
                        continue;
                    }
                    recovery_.phase = "Publishing";
                    recovery_began_.reset();
                    if (!started_emitted_)
                    {
                        pending_.push_back(
                            {operation_,
                             EventKind::Started,
                             "local publish progressed; remote presentation unknown"});
                        started_emitted_ = true;
                    }
                }
                else if (event.kind != EventKind::Finalizing)
                {
                    if (cancelled_)
                    {
                        finish(EventKind::Stopped, "publish cancelled");
                    }
                    else if (budget_expired_)
                    {
                        finish(EventKind::Failed, "publish recovery deadline exceeded");
                    }
                    else
                    {
                        failed_attempt(event);
                    }
                    break;
                }
            }
        }
        else if (recovery_.active && recovery_.phase == "Recovering" && now >= retry_at_)
        {
            begin_attempt();
        }
    }
    std::vector<Event> result;
    result.swap(pending_);
    return result;
}

StreamSnapshot RecoveringPublish::snapshot() const
{
    check_owner();
    auto result = last_;
    result.operation = operation_;
    result.phase = recovery_.phase;
    return result;
}

std::string RecoveringPublish::backend_name() const
{
    return "bounded-continuous-publish";
}

PublishRecoveryStatus RecoveringPublish::recovery_status() const
{
    check_owner();
    return recovery_;
}
} // namespace rkrobot
