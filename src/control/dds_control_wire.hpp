#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace rkrobot::ddscontrol
{
constexpr std::size_t sample_size = 4096;
constexpr std::size_t body_offset = 68;
constexpr std::size_t tag_offset = sample_size - 32;
constexpr std::size_t max_body = tag_offset - body_offset;
using Key = std::array<unsigned char, 32>;
using Nonce = std::array<unsigned char, 16>;

// IDL: struct ControlFrame { octet value[4096]; };
// Fixed octets avoid allocation from untrusted DDS string/sequence lengths.
struct Sample
{
    std::array<unsigned char, sample_size> value{};
};

struct Message
{
    Nonce nonce{};
    std::uint64_t sent_ms{};
    std::string expected_epoch;
    std::string body;
};

Key load_key(const std::string& path);
Nonce new_nonce();
std::uint64_t unix_milliseconds();
Sample seal(const Message& message, const Key& key);
std::optional<Message> open(const Sample& sample, const Key& key, std::uint64_t now_ms);
} // namespace rkrobot::ddscontrol
