#include "rkaiq_read_client.hpp"
#include <algorithm>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
std::string json_string(const std::string& value)
{
    std::ostringstream output;
    output << '"';
    for (unsigned char character : value)
    {
        if (character == '"' || character == '\\')
        {
            output << '\\' << character;
        }
        else if (character < 32)
        {
            output << "\\u" << std::hex << std::setw(4) << std::setfill('0') << unsigned(character)
                   << std::dec;
        }
        else
        {
            output << character;
        }
    }
    return output.str() + '"';
}

unsigned number(const std::string& value)
{
    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    {
        throw std::invalid_argument("Expected an unsigned integer");
    }
    const auto result = std::stoull(value);
    if (result > std::numeric_limits<unsigned>::max())
    {
        throw std::invalid_argument("Integer out of range");
    }
    return static_cast<unsigned>(result);
}

std::vector<rkrobot::IspReadQuery> query_list(const std::string& value)
{
    std::vector<rkrobot::IspReadQuery> result;
    std::istringstream input(value);
    std::string item;
    if (value.empty() || value.back() == ',')
    {
        throw std::invalid_argument("Empty query item");
    }
    while (std::getline(input, item, ','))
    {
        const auto query = rkrobot::parse_isp_read_query(item);
        if (std::find(result.begin(), result.end(), query) != result.end())
        {
            throw std::invalid_argument("Duplicate READ query");
        }
        result.push_back(query);
        if (result.size() > 14)
        {
            throw std::invalid_argument("Too many READ queries");
        }
    }
    return result;
}

struct Options
{
    std::string socket = "/tmp/UNIX.domain0";
    unsigned timeout_ms = 6000;
    std::optional<unsigned> peer_uid;
    std::vector<rkrobot::IspReadQuery> queries = query_list("version,mode,scene");
};

Options parse(int argc, char** argv)
{
    Options result;
    for (int index = 1; index < argc; ++index)
    {
        const std::string key = argv[index];
        if (++index >= argc)
        {
            throw std::invalid_argument("Missing argument for " + key);
        }
        const std::string value = argv[index];
        if (key == "--socket")
        {
            result.socket = value;
        }
        else if (key == "--timeout-ms")
        {
            result.timeout_ms = number(value);
        }
        else if (key == "--expect-peer-uid")
        {
            result.peer_uid = number(value);
        }
        else if (key == "--queries")
        {
            result.queries = query_list(value);
        }
        else
        {
            throw std::invalid_argument("Unknown argument: " + key);
        }
    }
    return result;
}

void print_reply(const rkrobot::IspReadReply& value)
{
    std::cout << "{\"query\":" << json_string(rkrobot::isp_read_query_name(value.query))
              << ",\"path\":" << json_string(rkrobot::isp_read_query_path(value.query))
              << ",\"sequence\":" << value.sequence << ",\"vendor_status\":" << value.vendor_status
              << ",\"note\":" << json_string(value.note)
              << ",\"payload_present\":" << (value.json_payload.empty() ? "false" : "true")
              << ",\"reply_json\":" << json_string(value.json_payload)
              << ",\"elapsed_ms\":" << value.elapsed_ms << '}';
}
} // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::string(argv[1]) == "--help")
    {
        std::cout
            << "isp_state_probe [--socket PATH] [--timeout-ms 50..10000] [--expect-peer-uid UID]\n"
               " [--queries "
               "version,mode,scene,exposure,awb-mode,awb-gain,awb-result,btnr,ynr,cnr,sharp,csm,"
               "ccm,lsc]\n"
               "READ-only RKAIQ 6.3 transport. No arbitrary path, JSON, command or setter.\n"
               "Timeout covers connection and the whole batch.\n"
               "Vendor JSON is returned as text; caller must validate schema and freshness.\n";
        return 0;
    }
    try
    {
        const auto options = parse(argc, argv);
        rkrobot::RkaiqReadClient client(options.socket, options.timeout_ms);
        if (options.peer_uid && client.peer_uid() != *options.peer_uid)
        {
            throw std::runtime_error("RKAIQ peer UID does not match expectation");
        }
        std::vector<rkrobot::IspReadReply> replies;
        std::string failure;
        bool missing = false;
        for (auto query : options.queries)
        {
            try
            {
                auto reply = client.read(query);
                missing = missing || reply.json_payload.empty();
                replies.push_back(std::move(reply));
            }
            catch (const std::exception& error)
            {
                failure = error.what();
                break;
            }
        }
        std::cout
            << std::setprecision(8)
            << "{\"scope\":\"RKAIQ READ transport; vendor JSON requires semantic validation\","
            << "\"read_only\":true,\"atomic_snapshot\":false,\"payload_schema_checked\":false,"
            << "\"deadline_scope\":\"connection_and_batch\","
            << "\"peer_pid\":" << client.peer_pid() << ",\"peer_uid\":" << client.peer_uid()
            << ",\"transport_batch_complete\":" << (failure.empty() ? "true" : "false")
            << ",\"all_payloads_present\":" << (!missing && failure.empty() ? "true" : "false")
            << ",\"transport_error\":" << (failure.empty() ? "null" : json_string(failure))
            << ",\"queries\":[";
        bool comma = false;
        for (const auto& reply : replies)
        {
            if (comma)
            {
                std::cout << ',';
            }
            comma = true;
            print_reply(reply);
        }
        std::cout << "]}\n";
        return !failure.empty() ? 1 : (missing ? 2 : 0);
    }
    catch (const std::exception& error)
    {
        std::cerr << "isp_state_probe: " << error.what() << '\n';
        return 1;
    }
}
