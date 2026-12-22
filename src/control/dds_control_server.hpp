#pragma once

#include "dds_control_transport.hpp"
#include <functional>

namespace rkrobot::ddscontrol
{
class Server
{
  public:
    using Handler = std::function<std::string(const Message&)>;
    explicit Server(const Options& options);
    void poll(const Handler& handler);

  private:
    Key key_;
    Transport transport_;
};
} // namespace rkrobot::ddscontrol
