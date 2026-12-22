#pragma once
#include "frequency_lease.hpp"

namespace rkrobot
{
class LinuxFrequencyPort final : public IFrequencyPort
{
  public:
    LinuxFrequencyPort();
    ~LinuxFrequencyPort() override;
    LinuxFrequencyPort(const LinuxFrequencyPort&) = delete;
    LinuxFrequencyPort& operator=(const LinuxFrequencyPort&) = delete;
    FrequencyState read() override;
    void write_minimum(unsigned khz) override;
    std::string boot_id() override;
    std::optional<FrequencyIntent> load() override;
    void save(const FrequencyIntent&) override;
    void clear() override;

  private:
    int directory_{-1}, lock_{-1};
};
} // namespace rkrobot
