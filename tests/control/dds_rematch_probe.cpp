#include "dds_control_transport.hpp"

#include <algorithm>
#include <stdexcept>
#include <chrono>
#include <deque>
#include <iostream>
#include <regex>
#include <set>
#include <thread>

int main(int argc, char** argv)
{
    using namespace rkrobot::ddscontrol;
    try
    {
        if (argc != 5)
        {
            throw std::invalid_argument("expected key, local address, peer and service");
        }
        Options options;
        options.key_file = argv[1];
        options.address = argv[2];
        options.peer = argv[3];
        options.service = argv[4];
        const auto key = load_key(options.key_file);
        Transport transport(options, false);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
        auto next_send = std::chrono::steady_clock::now();
        std::deque<Message> pending;
        std::set<std::string> epochs;
        bool disconnected = false;
        unsigned replies = 0;
        const std::regex epoch_pattern("\"runtime_epoch\":\"([^\"]+)\"");
        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto now = std::chrono::steady_clock::now();
            const bool matched = transport.matched();
            if (!epochs.empty() && !matched && !disconnected)
            {
                disconnected = true;
                std::cout << "{\"event\":\"unmatched\"}" << std::endl;
            }
            if (matched && now >= next_send)
            {
                Message request{
                    new_nonce(),
                    unix_milliseconds(),
                    {},
                    R"({"schema_version":1,"request_id":"rematch","caller_instance_id":"rematch-probe","command_type":"status"})"};
                auto sample = seal(request, key);
                if (transport.send(sample))
                {
                    pending.push_back(std::move(request));
                    if (pending.size() > 16)
                    {
                        pending.pop_front();
                    }
                }
                next_send = now + std::chrono::milliseconds(300);
            }
            Sample sample;
            for (unsigned batch = 0; batch < 4 && transport.take(sample); ++batch)
            {
                const auto response = open(sample, key, unix_milliseconds());
                if (!response)
                {
                    continue;
                }
                const auto found = std::find_if(pending.begin(),
                                                pending.end(),
                                                [&](const Message& request)
                                                {
                                                    return request.nonce == response->nonce;
                                                });
                if (found == pending.end())
                {
                    continue;
                }
                pending.erase(found);
                std::smatch match;
                if (response->body.find("\"ok\":true") == std::string::npos
                    || !std::regex_search(response->body, match, epoch_pattern))
                {
                    throw std::runtime_error("invalid status response");
                }
                ++replies;
                if (epochs.insert(match[1]).second)
                {
                    std::cout << "{\"event\":\"epoch\",\"value\":\"" << match[1] << "\"}"
                              << std::endl;
                }
                if (disconnected && epochs.size() == 2)
                {
                    std::cout << "{\"passed\":true,\"epochs\":2,\"replies\":" << replies
                              << ",\"persistent_participant\":true}" << std::endl;
                    return 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("rematching deadline exceeded");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
