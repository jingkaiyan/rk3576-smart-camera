#include "publish_recovery.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace
{
using namespace rkrobot;

void require(bool condition, const char* detail)
{
    if (!condition)
    {
        std::cerr << detail << '\n';
        std::exit(1);
    }
}

struct FakeState
{
    Operation operation;
    std::vector<Event> events;
    StreamSnapshot snapshot;
    bool cancelled{}, destroyed{};
};

class FakeStream final : public IStreamControl
{
  public:
    explicit FakeStream(std::shared_ptr<FakeState> state)
        : state_(std::move(state))
    {
    }

    ~FakeStream() override
    {
        state_->destroyed = true;
    }

    bool start(const Operation& op, const Spec&) override
    {
        state_->operation = op;
        return true;
    }

    void cancel(const Operation& op) override
    {
        if (op == state_->operation)
        {
            state_->cancelled = true;
        }
    }

    std::vector<Event> poll() override
    {
        auto events = state_->events;
        state_->events.clear();
        return events;
    }

    StreamSnapshot snapshot() const override
    {
        return state_->snapshot;
    }

    std::string backend_name() const override
    {
        return "fake";
    }

  private:
    std::shared_ptr<FakeState> state_;
};

struct Fixture
{
    Clock::time_point now{};
    std::vector<std::shared_ptr<FakeState>> instances;
    StreamOptions options;

    Fixture()
    {
        options.continuous = true;
        options.endpoint = "srt://127.0.0.1:19832?mode=caller";
    }

    std::unique_ptr<RecoveringPublish> create(PublishRetrySettings settings = {})
    {
        return std::make_unique<RecoveringPublish>(
            options,
            [this](const StreamOptions&)
            {
                auto next = std::make_shared<FakeState>();
                instances.push_back(next);
                return std::make_unique<FakeStream>(next);
            },
            settings,
            [this]
            {
                return now;
            });
    }

    void event(EventKind kind, const char* detail = "")
    {
        auto& s = *instances.back();
        s.events.push_back({s.operation, kind, detail});
    }

    void transport_failure()
    {
        instances.back()->snapshot.last_error = {"srtsink", "resource", 9};
        event(EventKind::Failed);
    }

    void advance(unsigned ms)
    {
        now += std::chrono::milliseconds(ms);
    }
};

const Operation user{"user-epoch", 7, 80};

void cancellation_and_stale_events()
{
    Fixture f;
    auto stream = f.create();
    require(stream->start(user, {}), "start accepted");
    require(!stream->start(user, {}), "active task cannot be replaced");
    f.event(EventKind::Started);
    require(stream->poll().size() == 1, "initial Started");
    f.transport_failure();
    require(stream->poll().empty(), "suppress failed attempt while retry scheduled");
    require(f.instances[0]->destroyed && stream->recovery_status().phase == "Recovering",
            "release before retry");
    f.advance(299);
    stream->poll();
    require(f.instances.size() == 1, "backoff enforced");
    f.advance(1);
    stream->poll();
    require(f.instances.size() == 2, "second attempt");
    require(stream->snapshot().video_buffers == 0, "new attempt counters start fresh");
    require(f.instances[1]->operation.generation != f.instances[0]->operation.generation,
            "fresh internal generation");
    f.instances[1]->events.push_back({f.instances[0]->operation, EventKind::Failed, "stale"});
    f.event(EventKind::Started);
    require(stream->poll().empty(), "no duplicate public Started");
    require(stream->recovery_status().ignored_events == 1
                && stream->recovery_status().phase == "Publishing",
            "ignore stale terminal");
    auto wrong = user;
    ++wrong.generation;
    stream->cancel(wrong);
    require(!f.instances.back()->cancelled, "wrong user generation cannot stop task");
    stream->cancel(user);
    f.event(EventKind::Started);
    f.transport_failure();
    const auto stopped = stream->poll();
    require(stopped.size() == 1 && stopped[0].kind == EventKind::Stopped
                && stopped[0].operation == user,
            "cancel wins terminal race");
    f.advance(60000);
    require(stream->poll().empty() && f.instances.size() == 2, "cancel prevents restart");
}

void retry_cap_and_wait_cancel()
{
    Fixture f;
    auto stream = f.create();
    stream->start(user, {});
    for (unsigned i = 0; i < 2; ++i)
    {
        f.transport_failure();
        require(stream->poll().empty(), "retry terminal suppression");
        f.advance(300u << i);
        stream->poll();
        f.event(EventKind::Started);
        stream->poll();
        f.advance(60000); // Healthy time clears the outage deadline, not the session retry cap.
    }
    f.transport_failure();
    const auto events = stream->poll();
    require(events.size() == 1 && events[0].kind == EventKind::Failed, "finite retry cap");
    require(f.instances.size() == 3 && !stream->recovery_status().active,
            "one initial plus two retries");
    require(stream->start(user, {}), "explicit user restart allowed");
    const auto generation = f.instances.back()->operation.generation;
    require(generation > 3, "generation never reused on explicit start");
    f.transport_failure();
    stream->poll();
    stream->cancel(user);
    require(stream->poll()[0].kind == EventKind::Stopped, "cancel during wait");
    f.advance(50000);
    stream->poll();
    require(f.instances.size() == 4, "no retry after wait cancellation");
}

void deadline_and_permanent_error()
{
    Fixture f;
    PublishRetrySettings settings;
    settings.recovery_budget_ms = 1000;
    auto stream = f.create(settings);
    stream->start(user, {});
    f.transport_failure();
    stream->poll();
    f.advance(300);
    stream->poll();
    f.advance(700);
    stream->poll();
    require(f.instances.back()->cancelled && stream->recovery_status().phase == "Stopping",
            "cancel expired attempt");
    f.event(EventKind::Stopped);
    require(stream->poll()[0].kind == EventKind::Failed,
            "deadline is failure not user cancellation");
    stream->start(user, {});
    f.instances.back()->snapshot.last_error = {"mpph265enc", "stream", 1};
    f.event(EventKind::Failed);
    require(stream->poll()[0].kind == EventKind::Failed && stream->recovery_status().retries == 0,
            "no codec retry");
    settings.first_delay_ms = 1200;
    settings.max_delay_ms = 1200;
    auto waiting = f.create(settings);
    waiting->start(user, {});
    f.transport_failure();
    waiting->poll();
    f.advance(1000);
    require(waiting->poll()[0].kind == EventKind::Failed, "deadline also bounds backoff");
}

void reject_invalid_configuration_and_factory_errors()
{
    Fixture f;
    f.options.continuous = false;
    bool rejected = false;
    try
    {
        f.create();
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    require(rejected, "bounded recovery is not a recording or finite stream wrapper");
    f.options.continuous = true;
    RecoveringPublish stream(f.options,
                             [](const StreamOptions&) -> std::unique_ptr<IStreamControl>
                             {
                                 throw std::runtime_error("secret endpoint token");
                             });
    Spec invalid;
    invalid.duration_ms = 1000;
    require(!stream.start(user, invalid), "finite duration rejected");
    require(stream.start(user, {}), "factory failure delivered asynchronously");
    require(!stream.start(user, {}), "unconsumed terminal cannot be overwritten");
    const auto events = stream.poll();
    require(events.size() == 1 && events[0].kind == EventKind::Failed
                && events[0].detail.find("secret") == std::string::npos,
            "sanitize factory error");
}

void queue_retry_contract(MediaFailureReason reason)
{
    for (unsigned scenario = 0; scenario < 4; ++scenario)
    {
        Fixture f;
        auto stream = f.create();
        require(stream->start(user, {}), "Start queue retry fixture");
        auto& error = f.instances.back()->snapshot.last_error;
        error = {scenario == 2 ? "fdsink" : "appsrc", scenario == 3 ? "stream" : "resource", 14};
        if (scenario != 1)
        {
            error.reason = reason;
        }
        f.event(EventKind::Failed);
        const auto events = stream->poll();
        if (scenario == 0)
        {
            require(events.empty() && stream->recovery_status().phase == "Recovering",
                    "Typed typed queue failure was not retried");
            require(stream->recovery_status().last_failure.reason == reason,
                    "Last recovery cause was lost");
            f.advance(300);
            stream->poll();
            require(f.instances.size() == 2, "Retry did not create a fresh attempt");
            stream->cancel(user);
            f.event(EventKind::Stopped);
            stream->poll();
            f.advance(60000);
            stream->poll();
            require(f.instances.size() == 2, "Cancellation restarted an typed queue retry");
        }
        else
        {
            require(events.size() == 1 && events[0].kind == EventKind::Failed
                        && stream->recovery_status().retries == 0,
                    "Disk, untagged or non-resource failure was incorrectly retried");
        }
    }
}

} // namespace

int main()
{
    for (const auto reason : {MediaFailureReason::EncodedConsumerQueueLimit,
                              MediaFailureReason::PcmConsumerQueueLimit,
                              MediaFailureReason::RawConsumerQueueLimit})
    {
        queue_retry_contract(reason);
    }
    cancellation_and_stale_events();
    retry_cap_and_wait_cancel();
    deadline_and_permanent_error();
    reject_invalid_configuration_and_factory_errors();
    std::cout << "Publish recovery contracts passed\n";
}
