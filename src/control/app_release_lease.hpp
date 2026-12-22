#pragma once
#include <filesystem>

namespace rkrobot
{
// Held throughout the UI lifetime, including direct executable launches.
class AppReleaseLease
{
  public:
    explicit AppReleaseLease(const std::filesystem::path& project);
    ~AppReleaseLease();
    AppReleaseLease(const AppReleaseLease&) = delete;
    AppReleaseLease& operator=(const AppReleaseLease&) = delete;

  private:
    int descriptor_{-1};
};
} // namespace rkrobot
