#include "dds_control_transport.hpp"

#include <charconv>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
struct Arguments
{
    rkrobot::ddscontrol::Options dds;
    std::string epoch;
    unsigned timeout_ms{5000};
};

unsigned number(const std::string& value, unsigned limit)
{
    unsigned result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || result > limit)
    {
        throw std::invalid_argument("invalid numeric option");
    }
    return result;
}

Arguments parse(int argc, char** argv)
{
    Arguments args;
    for (int index = 1; index < argc; index += 2)
    {
        if (index + 1 >= argc)
        {
            throw std::invalid_argument("missing option value");
        }
        const std::string option = argv[index];
        const std::string value = argv[index + 1];
        if (option == "--domain")
        {
            args.dds.domain = number(value, 100);
        }
        else if (option == "--service")
        {
            args.dds.service = value;
        }
        else if (option == "--address")
        {
            args.dds.address = value;
        }
        else if (option == "--peer")
        {
            args.dds.peer = value;
        }
        else if (option == "--key-file")
        {
            args.dds.key_file = value;
        }
        else if (option == "--epoch")
        {
            args.epoch = value;
        }
        else if (option == "--timeout-ms")
        {
            args.timeout_ms = number(value, 10000);
            if (args.timeout_ms < 100)
            {
                throw std::invalid_argument("invalid timeout");
            }
        }
        else
        {
            throw std::invalid_argument("unknown DDS client option");
        }
    }
    if (args.dds.key_file.empty())
    {
        throw std::invalid_argument("--key-file is required");
    }
    return args;
}
} // namespace

int main(int argc, char** argv)
{
    using namespace rkrobot::ddscontrol;
    try
    {
        const auto args = parse(argc, argv);
        const auto key = load_key(args.dds.key_file);
        std::array<char, max_body + 1> input{};
        std::cin.read(input.data(), input.size());
        const auto count = static_cast<std::size_t>(std::cin.gcount());
        if (!count || count > max_body)
        {
            throw std::invalid_argument("invalid command length");
        }
        Transport transport(args.dds, false);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(args.timeout_ms);
        Message request{new_nonce(), 0, args.epoch, std::string(input.data(), count)};
        bool sent = false;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (!sent && transport.matched())
            {
                request.sent_ms = unix_milliseconds();
                auto encoded = seal(request, key);
                sent = transport.send(encoded);
            }
            Sample sample;
            for (unsigned batch = 0; batch < 4 && transport.take(sample); ++batch)
            {
                const auto response = open(sample, key, unix_milliseconds());
                if (response && response->nonce == request.nonce)
                {
                    std::cout << response->body << '\n';
                    return 0;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::cerr << "DDS control timeout\n";
        return 2;
    }
    catch (const std::exception&)
    {
        // Never log the command, key, or endpoints received from the command line.
        std::cerr << "DDS control request failed\n";
        return 1;
    }
}
