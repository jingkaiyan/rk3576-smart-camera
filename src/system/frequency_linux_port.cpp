#include "frequency_linux_port.hpp"
#include <cerrno>
#include <fstream>
#include <iostream>
#include <thread>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rkrobot
{
namespace
{
const std::string policy = "/sys/devices/system/cpu/cpufreq/policy4/";

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

std::string bounded_read(int descriptor, std::size_t maximum)
{
    std::string value(maximum + 1, '\0');
    const auto size = ::read(descriptor, value.data(), value.size());
    require(size > 0 && std::size_t(size) <= maximum, "Invalid frequency/state file size");
    value.resize(size);
    return value;
}

std::string read_file(const std::string& path)
{
    const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    require(descriptor >= 0, "Cannot open frequency observation");
    try
    {
        auto result = bounded_read(descriptor, 1024);
        close(descriptor);
        return result;
    }
    catch (...)
    {
        close(descriptor);
        throw;
    }
}

unsigned number(const std::string& path)
{
    std::istringstream input(read_file(path));
    unsigned value{};
    require(bool(input >> value) && (input >> std::ws).eof(), "Invalid frequency number");
    return value;
}
} // namespace

LinuxFrequencyPort::LinuxFrequencyPort()
{
    require(geteuid() == 0, "Frequency guard requires its dedicated root service");
    directory_ = open("/var/lib/rk3576-frequency", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);

    struct stat state
    {
    };

    require(directory_ >= 0 && fstat(directory_, &state) == 0 && state.st_uid == 0
                && (state.st_mode & 0777) == 0700,
            "Frequency state directory must be private and root-owned");
    lock_ = openat(directory_, "owner", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    require(lock_ >= 0 && fstat(lock_, &state) == 0 && S_ISREG(state.st_mode) && state.st_uid == 0
                && state.st_nlink == 1 && (state.st_mode & 0777) == 0600,
            "Invalid frequency ownership lock");
    require(flock(lock_, LOCK_EX | LOCK_NB) == 0, "Frequency state already owned");
}

LinuxFrequencyPort::~LinuxFrequencyPort()
{
    if (lock_ >= 0)
    {
        close(lock_);
    }
    if (directory_ >= 0)
    {
        close(directory_);
    }
}

FrequencyState LinuxFrequencyPort::read()
{
    FrequencyState result{
        number(policy + "scaling_min_freq"), number(policy + "scaling_max_freq"), {}};
    std::istringstream input(read_file(policy + "scaling_available_frequencies"));
    unsigned value{};
    while (input >> value)
    {
        require(result.available.size() < 64, "Too many supported frequencies");
        result.available.push_back(value);
    }
    require(input.eof() && !result.available.empty(), "Missing supported frequency table");
    return result;
}

void LinuxFrequencyPort::write_minimum(unsigned khz)
{
    const auto text = std::to_string(khz) + "\n";
    const int descriptor =
        open((policy + "scaling_min_freq").c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    require(descriptor >= 0, "Cannot open policy4 minimum for writing");
    const auto size = write(descriptor, text.data(), text.size());
    const auto closed = close(descriptor);
    require(size == ssize_t(text.size()) && closed == 0, "Cannot write policy4 minimum");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    unsigned matched = 0, observed = 0;
    while (std::chrono::steady_clock::now() < deadline)
    {
        observed = number(policy + "scaling_min_freq");
        matched = observed == khz ? matched + 1 : 0;
        if (matched >= 2)
        {
            std::cerr << "policy4 minimum confirmed: " << khz << " kHz\n";
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::cerr << "policy4 minimum unconfirmed: requested=" << khz << " observed=" << observed
              << '\n';
    throw std::runtime_error("Policy4 write not confirmed; recovery intent retained");
}

std::string LinuxFrequencyPort::boot_id()
{
    auto value = read_file("/proc/sys/kernel/random/boot_id");
    require(value.size() == 37 && value.back() == '\n', "Invalid boot identity");
    value.pop_back();
    return value;
}

std::optional<FrequencyIntent> LinuxFrequencyPort::load()
{
    const int descriptor = openat(directory_, "intent", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0 && errno == ENOENT)
    {
        return std::nullopt;
    }
    require(descriptor >= 0, "Cannot load frequency intent");
    std::string value;
    try
    {
        struct stat state
        {
        };

        require(fstat(descriptor, &state) == 0 && S_ISREG(state.st_mode) && state.st_uid == 0
                    && state.st_nlink == 1 && (state.st_mode & 0777) == 0600,
                "Invalid frequency intent identity");
        value = bounded_read(descriptor, 128);
        close(descriptor);
    }
    catch (...)
    {
        close(descriptor);
        throw;
    }
    std::istringstream input(value);
    unsigned version{};
    FrequencyIntent intent;
    require(bool(input >> version >> intent.original >> intent.applied >> intent.boot)
                && version == 1 && intent.applied == FrequencyLease::floor_khz
                && intent.original < intent.applied && intent.boot.size() == 36
                && (input >> std::ws).eof(),
            "Invalid frequency intent contents");
    return intent;
}

void LinuxFrequencyPort::save(const FrequencyIntent& intent)
{
    // The directory is locked and root-only. A prior temporary file is never read as intent.
    require(unlinkat(directory_, "intent.tmp", 0) == 0 || errno == ENOENT,
            "Cannot remove stale temporary intent");
    const int descriptor = openat(
        directory_, "intent.tmp", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    require(descriptor >= 0, "Cannot create write-ahead frequency intent");
    const auto text = "1 " + std::to_string(intent.original) + " " + std::to_string(intent.applied)
                      + " " + intent.boot + "\n";
    const auto size = write(descriptor, text.data(), text.size());
    const auto synced = fsync(descriptor);
    const auto closed = close(descriptor);
    require(size == ssize_t(text.size()) && synced == 0 && closed == 0,
            "Frequency intent not durable; sysfs unchanged");
    require(renameat(directory_, "intent.tmp", directory_, "intent") == 0 && fsync(directory_) == 0,
            "Cannot publish frequency intent");
}

void LinuxFrequencyPort::clear()
{
    require((unlinkat(directory_, "intent", 0) == 0 || errno == ENOENT) && fsync(directory_) == 0,
            "Cannot durably clear frequency intent");
}
} // namespace rkrobot
