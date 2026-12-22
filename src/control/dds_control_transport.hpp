#pragma once

#include "dds_control_wire.hpp"
#include <memory>

namespace rkrobot::ddscontrol
{
struct Options
{
    unsigned domain{73};
    std::string service{"media"};
    std::string address{"127.0.0.1"};
    std::string peer{"127.0.0.1"};
    std::string key_file;
};

class Transport
{
  public:
    Transport(const Options& options, bool server);
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    bool send(Sample& sample);
    bool take(Sample& sample);
    bool matched() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot::ddscontrol
