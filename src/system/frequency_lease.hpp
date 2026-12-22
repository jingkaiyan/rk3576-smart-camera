#pragma once
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rkrobot
{
using FrequencyClock = std::chrono::steady_clock;

struct FrequencyState
{
    unsigned minimum{}, maximum{};
    std::vector<unsigned> available;
};

struct FrequencyIntent
{
    unsigned original{}, applied{};
    std::string boot;
};

// Persistence is write-ahead: a process may die between any two port calls.
class IFrequencyPort
{
  public:
    virtual ~IFrequencyPort() = default;
    virtual FrequencyState read() = 0;
    virtual void write_minimum(unsigned khz) = 0;
    virtual std::string boot_id() = 0;
    virtual std::optional<FrequencyIntent> load() = 0;
    virtual void save(const FrequencyIntent&) = 0;
    virtual void clear() = 0;
};

// One connection/owner, fixed 1.2GHz floor, 2.5s renewable lease.
// Never changes governor, maximum, OPPs, cpuidle or CPU online state.
class FrequencyLease
{
  public:
    explicit FrequencyLease(IFrequencyPort& port);
    FrequencyLease(const FrequencyLease&) = delete;
    FrequencyLease& operator=(const FrequencyLease&) = delete;
    void recover();
    bool renew(FrequencyClock::time_point now);
    void release();
    void tick(FrequencyClock::time_point now);

    const std::string& state() const
    {
        return state_;
    }

    bool active() const
    {
        return deadline_.has_value();
    }

    static constexpr unsigned floor_khz = 1200000;

  private:
    IFrequencyPort& port_;
    std::optional<FrequencyClock::time_point> deadline_;
    std::string state_{"Idle"};
    std::optional<unsigned> held_minimum_;
    bool faulted_{};
    void restore();
};
} // namespace rkrobot
