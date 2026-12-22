#include "dds_control_wire.hpp"
#include <sys/stat.h>
#include <unistd.h>
#include <cassert>
#include <fstream>
#include <iostream>

int main()
{
    using namespace rkrobot::ddscontrol;
    Key key{};
    key[0] = 17;
    const Message message{new_nonce(), 100000, "", R"({"request_id":"one"})"};
    const auto sample = seal(message, key);
    const auto decoded = open(sample, key, 100001);
    assert(decoded && decoded->body == message.body && decoded->nonce == message.nonce);
    Key wrong{};
    assert(!open(sample, wrong, 100001));
    auto changed = sample;
    changed.value[body_offset] ^= 1;
    assert(!open(changed, key, 100001));
    assert(!open(sample, key, 105001));
    assert(open(sample, key, 105000));
    assert(!open(sample, key, 98999));
    assert(open(sample, key, 99000));
    bool rejected = false;
    try
    {
        auto too_large = message;
        too_large.body.assign(max_body + 1, 'x');
        seal(too_large, key);
    }
    catch (const std::invalid_argument&)
    {
        rejected = true;
    }
    assert(rejected);
    auto epoch_message = message;
    epoch_message.expected_epoch = "01234567-0123-0123-0123-012345678901";
    const auto with_epoch = open(seal(epoch_message, key), key, 100001);
    assert(with_epoch && with_epoch->expected_epoch == epoch_message.expected_epoch);
    const auto path = "/tmp/rkrobot-dds-key-test-" + std::to_string(getpid());
    {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(key.data()), key.size());
    }
    assert(chmod(path.c_str(), 0600) == 0);
    assert(load_key(path) == key);
    assert(chmod(path.c_str(), 0644) == 0);
    rejected = false;
    try
    {
        load_key(path);
    }
    catch (const std::runtime_error&)
    {
        rejected = true;
    }
    assert(unlink(path.c_str()) == 0);
    assert(rejected);
    std::cout << "DDS frame authentication, freshness, epoch and key permissions passed\n";
}
