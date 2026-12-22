#include "display_health.hpp"
#include "linux_resource_metrics.hpp"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QJsonDocument>
#include <QJsonObject>
#include <chrono>
#include <thread>
#include <fstream>
#include <iostream>
#include <cmath>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
std::string read(const std::string& path)
{
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
    {
        return {};
    }

    struct stat info
    {
    };

    char data[4097];
    const auto count =
        fstat(fd, &info) == 0 && S_ISREG(info.st_mode) ? ::read(fd, data, sizeof(data)) : -1;
    close(fd);
    if (count <= 0 || count > 4096)
    {
        return {};
    }
    std::string value(data, static_cast<std::size_t>(count));
    while (!value.empty() && (value.back() == '\n' || value.back() == '\r'))
    {
        value.pop_back();
    }
    return value;
}

std::optional<std::uint64_t> frame(const std::string& path)
{
    const auto text = read(path);
    const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(text));
    const auto obj = doc.object();
    const auto value = obj.value("frames");
    const auto n = value.toDouble(-1);
    if (!doc.isObject() || !value.isDouble() || n < 0 || n >= 9007199254740992.0
        || std::floor(n) != n || obj.value("format") != "ARGB8888"
        || obj.value("width").toInt() != 1280 || obj.value("height").toInt() != 720)
    {
        return {};
    }
    return static_cast<std::uint64_t>(n);
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser p;
    p.addHelpOption();
    p.addOption({"pid", "Exact Qt PID to observe", "pid"});
    p.addOption({"seconds", "Observation duration 1..300", "seconds", "30"});
    p.addOption({"metadata",
                 "Absolute read-only mirror metadata path",
                 "path",
                 "/run/user/1000/rk3576-drm-remote/ready.json"});
    p.process(app);
    bool valid_pid = false, valid_seconds = false;
    const auto pid = p.value("pid").toULongLong(&valid_pid);
    const int seconds = p.value("seconds").toInt(&valid_seconds);
    if (!valid_pid || !pid || !valid_seconds || seconds < 1 || seconds > 300
        || !p.value("metadata").startsWith('/'))
    {
        return 2;
    }
    const auto stat_path = "/proc/" + std::to_string(pid) + "/stat";
    const auto initial = rkrobot::parse_process_counters(read(stat_path));
    const auto boot = read("/proc/sys/kernel/random/boot_id");
    if (!initial || boot.empty())
    {
        return 2;
    }
    rkrobot::DisplayHealth health(boot);
    const auto start = std::chrono::steady_clock::now();
    const char* state = "Observing";
    for (int sample = 0; sample <= seconds; ++sample)
    {
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
        const auto process = rkrobot::parse_process_counters(read(stat_path));
        auto observed = rkrobot::ObservedProcess::Unknown;
        if (process)
        {
            observed = process->start_ticks != initial->start_ticks
                           ? rkrobot::ObservedProcess::Reused
                       : process->state == 'Z' ? rkrobot::ObservedProcess::Exited
                                               : rkrobot::ObservedProcess::Alive;
        }
        else if (access(stat_path.c_str(), F_OK) != 0 && errno == ENOENT)
        {
            observed = rkrobot::ObservedProcess::Exited;
        }
        const auto count = frame(p.value("metadata").toStdString());
        state = health.observe(static_cast<std::uint64_t>(now),
                               read("/proc/sys/kernel/random/boot_id"),
                               observed,
                               count);
        QJsonObject row{
            {"type", "display-health"},
            {"elapsed_ms", static_cast<double>(now)},
            {"pid", static_cast<double>(pid)},
            {"state", state},
            {"mirror_frames", count ? QJsonValue(static_cast<double>(*count)) : QJsonValue()},
            {"scope", "mirror publication and process identity only; no camera/scanout assertion"}};
        std::cout << QJsonDocument(row).toJson(QJsonDocument::Compact).constData() << '\n'
                  << std::flush;
        if (!std::cout)
        {
            return 2;
        }
        if (sample < seconds)
        {
            std::this_thread::sleep_until(start + std::chrono::seconds(sample + 1));
        }
    }
    return std::string(state) == "MirrorProgressing" ? 0 : 1;
}
