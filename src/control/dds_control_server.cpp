#include "dds_control_server.hpp"

namespace rkrobot::ddscontrol
{
Server::Server(const Options& options)
    : key_(load_key(options.key_file)),
      transport_(options, true)
{
}

void Server::poll(const Handler& handler)
{
    // Called only by the existing task owner, never by a DDS callback thread.
    for (unsigned count = 0; count < 4; ++count)
    {
        Sample sample;
        if (!transport_.take(sample))
        {
            break;
        }
        const auto message = open(sample, key_, unix_milliseconds());
        if (!message)
        {
            continue;
        }
        auto reply = handler(*message);
        if (reply.empty() || reply.size() > max_body)
        {
            reply = R"({"schema_version":1,"ok":false,"error":"ResponseTooLarge"})";
        }
        Message response{
            message->nonce, unix_milliseconds(), message->expected_epoch, std::move(reply)};
        auto encoded = seal(response, key_);
        // A failed bounded write does not roll back a command. Clients retry the
        // SAME caller/request/spec; Controller owns the idempotent receipt.
        transport_.send(encoded);
    }
}
} // namespace rkrobot::ddscontrol
