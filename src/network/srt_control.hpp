#pragma once
#include <memory>

namespace rkrobot
{
class SrtControl
{
  public:
    explicit SrtControl(const char* token_file);
    ~SrtControl();
    unsigned clients() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
