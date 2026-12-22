#pragma once
#include "media_stream.hpp"
#include <functional>
#include <optional>

namespace rkrobot
{
struct PublishRetrySettings
{
    unsigned max_retries{2}; // Per explicit user start; success does not replenish this limit.
    unsigned first_delay_ms{300};
    unsigned max_delay_ms{1200};
    unsigned recovery_budget_ms{12000}; // Per outage, including attempts awaiting Started.
};

struct PublishRecoveryStatus
{
    std::string phase{"Idle"};
    unsigned attempts{}, retries{};
    std::uint64_t attempt_generation{}, ignored_events{};
    bool active{false};
    MediaDiagnostic last_failure{};
};

// Control-owner facade around one-attempt IStreamControl backends. It never
// retries recordings or changes endpoints. The factory must not call back here.
class RecoveringPublish final : public IStreamControl
{
  public:
    using Factory = std::function<std::unique_ptr<IStreamControl>(const StreamOptions&)>;
    using Now = std::function<Clock::time_point()>;
    RecoveringPublish(StreamOptions options,
                      Factory factory,
                      PublishRetrySettings settings = {},
                      Now now = Clock::now);
    ~RecoveringPublish() override;
    bool supports_spec(const Spec&) const override;
    bool start(const Operation&, const Spec&) override;
    void cancel(const Operation&) override;
    std::vector<Event> poll() override;
    StreamSnapshot snapshot() const override;
    std::string backend_name() const override;
    PublishRecoveryStatus recovery_status() const;

  private:
    void check_owner() const;
    void begin_attempt();
    void finish(EventKind kind, const char* detail);
    void failed_attempt(const Event& event);
    bool retryable(const Event& event) const;
    StreamOptions options_;
    Factory factory_;
    PublishRetrySettings settings_;
    Now now_;
    std::thread::id owner_{std::this_thread::get_id()};
    std::unique_ptr<IStreamControl> backend_;
    Operation operation_, attempt_;
    PublishRecoveryStatus recovery_;
    StreamSnapshot last_;
    std::optional<Clock::time_point> recovery_began_;
    Clock::time_point retry_at_{};
    std::uint64_t next_generation_{};
    bool cancelled_{false}, budget_expired_{false}, started_emitted_{false};
    std::vector<Event> pending_;
};
} // namespace rkrobot
