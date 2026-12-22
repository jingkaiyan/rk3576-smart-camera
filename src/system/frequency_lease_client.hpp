#pragma once
#include "frequency_lease.hpp"

namespace rkrobot
{
// Nonblocking GUI-side capability; the service authenticates SO_PEERCRED.
class FrequencyLeaseClient
{
  public:
    FrequencyLeaseClient() = default;
    ~FrequencyLeaseClient();
    FrequencyLeaseClient(const FrequencyLeaseClient&) = delete;
    FrequencyLeaseClient& operator=(const FrequencyLeaseClient&) = delete;
    void enable();
    void update(bool boost, FrequencyClock::time_point now);
    void disconnect();

    bool enabled() const
    {
        return enabled_;
    }

    bool connected() const
    {
        return descriptor_ >= 0;
    }

    const std::string& state() const
    {
        return state_;
    }

  private:
    bool enabled_{}, pending_{}, last_boost_{};
    int descriptor_{-1};
    std::string state_{"Disabled"};
    FrequencyClock::time_point next_attempt_{}, last_send_{};
};
} // namespace rkrobot
