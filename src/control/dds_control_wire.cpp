#include "dds_control_wire.hpp"

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace rkrobot::ddscontrol
{
namespace
{
constexpr std::array<unsigned char, 4> magic{{'R', 'K', 'D', '1'}};

Key authenticate(const Sample& sample, const Key& key)
{
    Key tag{};
    unsigned length = 0;
    if (!HMAC(EVP_sha256(),
              key.data(),
              key.size(),
              sample.value.data(),
              tag_offset,
              tag.data(),
              &length)
        || length != tag.size())
    {
        throw std::runtime_error("control authentication unavailable");
    }
    return tag;
}

bool valid_epoch(const std::string& epoch)
{
    if (epoch.empty())
    {
        return true; // Status only; the owner enforces this before dispatch.
    }
    if (epoch.size() != 36)
    {
        return false;
    }
    return std::all_of(epoch.begin(),
                       epoch.end(),
                       [](unsigned char value)
                       {
                           return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')
                                  || value == '-';
                       });
}
} // namespace

Key load_key(const std::string& path)
{
    const int descriptor = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0)
    {
        throw std::runtime_error("cannot open control key");
    }

    struct stat status
    {
    };

    const bool valid = fstat(descriptor, &status) == 0 && S_ISREG(status.st_mode)
                       && status.st_uid == getuid() && (status.st_mode & 0777) == 0600
                       && status.st_size == 32 && status.st_nlink == 1;
    Key key{};
    const auto count = valid ? read(descriptor, key.data(), key.size()) : -1;
    close(descriptor);
    if (!valid || count != static_cast<ssize_t>(key.size()))
    {
        throw std::runtime_error("control key must be an owned 0600 regular 32-byte file");
    }
    return key;
}

Nonce new_nonce()
{
    Nonce nonce{};
    if (RAND_bytes(nonce.data(), nonce.size()) != 1)
    {
        throw std::runtime_error("control nonce unavailable");
    }
    return nonce;
}

std::uint64_t unix_milliseconds()
{
    const auto elapsed = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
}

Sample seal(const Message& message, const Key& key)
{
    if (!valid_epoch(message.expected_epoch) || message.body.empty()
        || message.body.size() > max_body || message.body.find('\0') != std::string::npos)
    {
        throw std::invalid_argument("invalid control frame");
    }
    Sample sample;
    std::copy(magic.begin(), magic.end(), sample.value.begin());
    std::copy(message.nonce.begin(), message.nonce.end(), sample.value.begin() + 4);
    for (unsigned index = 0; index < 8; ++index)
    {
        sample.value[20 + index] = (message.sent_ms >> (56 - index * 8)) & 0xff;
    }
    std::copy(
        message.expected_epoch.begin(), message.expected_epoch.end(), sample.value.begin() + 28);
    sample.value[64] = (message.body.size() >> 8) & 0xff;
    sample.value[65] = message.body.size() & 0xff;
    std::copy(message.body.begin(), message.body.end(), sample.value.begin() + body_offset);
    const auto tag = authenticate(sample, key);
    std::copy(tag.begin(), tag.end(), sample.value.begin() + tag_offset);
    return sample;
}

std::optional<Message> open(const Sample& sample, const Key& key, std::uint64_t now_ms)
{
    const auto tag = authenticate(sample, key);
    if (CRYPTO_memcmp(tag.data(), sample.value.data() + tag_offset, tag.size()) != 0
        || !std::equal(magic.begin(), magic.end(), sample.value.begin()))
    {
        return std::nullopt;
    }
    Message message;
    std::copy_n(sample.value.begin() + 4, message.nonce.size(), message.nonce.begin());
    for (unsigned index = 0; index < 8; ++index)
    {
        message.sent_ms = (message.sent_ms << 8) | sample.value[20 + index];
    }
    // Signed wall time bounds network replay. Task timeouts still use steady_clock.
    if ((now_ms >= message.sent_ms && now_ms - message.sent_ms > 5000)
        || (message.sent_ms > now_ms && message.sent_ms - now_ms > 1000))
    {
        return std::nullopt;
    }
    const auto* epoch = reinterpret_cast<const char*>(sample.value.data() + 28);
    if (*epoch != '\0')
    {
        message.expected_epoch.assign(epoch, 36);
    }
    if (!valid_epoch(message.expected_epoch) || sample.value[66] != 0 || sample.value[67] != 0)
    {
        return std::nullopt;
    }
    const auto length = (static_cast<unsigned>(sample.value[64]) << 8) | sample.value[65];
    if (!length || length > max_body)
    {
        return std::nullopt;
    }
    message.body.assign(reinterpret_cast<const char*>(sample.value.data() + body_offset), length);
    if (message.body.find('\0') != std::string::npos)
    {
        return std::nullopt;
    }
    return message;
}
} // namespace rkrobot::ddscontrol
