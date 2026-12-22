#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <iostream>

namespace
{
QString root;

QString path(const QString& name)
{
    return root + name;
}

QJsonValue text(const QString& name)
{
    QFile file(path(name));
    if (!file.open(QIODevice::ReadOnly))
        return QJsonValue::Null;
    const auto bytes = file.read(256 * 1024 + 1);
    // sysfs advertises page-sized files even when the value is only a few bytes.
    if (bytes.size() > 256 * 1024 || file.error() != QFileDevice::NoError)
        return QJsonValue::Null;
    return QString::fromUtf8(bytes).trimmed();
}

QJsonObject digest(const QString& name)
{
    QFile file(path(name));
    QJsonObject result{{"path", name}};
    if (!file.open(QIODevice::ReadOnly))
    {
        result["status"] = "unreadable";
        return result;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&file))
    {
        result["status"] = "read_error";
        return result;
    }
    result["status"] = "read";
    result["sha256"] = QString::fromLatin1(hash.result().toHex());
    return result;
}

QJsonObject isp()
{
    const auto requested = text("/sys/module/video_rkisp/parameters/rdbk_auto");
    const auto report = text("/proc/rkisp-vir2");
    QString actual = "unknown";
    if (report.toString().contains("Isp offline mode:"))
        actual = "readback";
    else if ((report.toString().contains("Isp online mode:")
             || report.toString().contains("Isp online frame:")))
        actual = "online";
    QJsonValue matches = QJsonValue::Null;
    const auto mode = requested.toString();
    if (actual != "unknown" && (mode == "Y" || mode == "N"))
        matches = (mode == "Y") == (actual == "readback");
    return {{"requested_rdbk_auto", requested},
            {"actual_route", actual},
            {"request_matches_observation", matches},
            {"driver_report", report}};
}

QJsonArray policies()
{
    QJsonArray result;
    const QString base = "/sys/devices/system/cpu/cpufreq/";
    for (const auto& name : QDir(path(base)).entryList({"policy*"}, QDir::Dirs | QDir::NoDotAndDotDot))
    {
        QJsonObject policy{{"name", name}};
        for (const auto* field : {"affected_cpus", "scaling_governor", "scaling_min_freq",
                                  "scaling_max_freq", "scaling_cur_freq"})
            policy[field] = text(base + name + "/" + field);
        result.append(policy);
    }
    return result;
}

QJsonArray processes()
{
    QJsonArray result;
    const QStringList managed{"video_ui", "dma_capture_ser", "stream_service", "rkaiq_3A_server"};
    for (const auto& pid : QDir(path("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot))
    {
        if (!QRegularExpression("^[0-9]+$").match(pid).hasMatch())
            continue;
        const auto prefix = "/proc/" + pid;
        const auto comm = text(prefix + "/comm");
        if (!managed.contains(comm.toString()))
            continue;
        // Re-read stat after hashing: a process that exited or was reused is not a stable sample.
        const auto before = text(prefix + "/stat");
        auto binary = digest(prefix + "/exe");
        const auto after = text(prefix + "/stat");
        const auto start = [](const QJsonValue& stat)
        {
            const auto value = stat.toString();
            return value.mid(value.lastIndexOf(')') + 2).split(' ').value(19);
        };
        const auto begin = start(before), end = start(after);
        result.append(QJsonObject{{"pid", pid}, {"comm", comm}, {"executable", binary},
                                  {"start_ticks", begin},
                                  {"identity_stable", !begin.isEmpty() && begin == end}});
    }
    return result;
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--root")
        root = QDir::cleanPath(args[2]);
    else if (args.size() != 1)
    {
        std::cerr << "Usage: runtime_baseline_probe [--root fixture-directory]\n";
        return 2;
    }
    QJsonArray artifacts;
    for (const auto* name : {"/opt/rk3576/bin/video_ui", "/opt/rk3576/bin/dma_capture_service",
                             "/opt/rk3576/bin/stream_service", "/sys/firmware/fdt",
                             "/opt/rk3576/config/imx415-bt709-full.json",
                             "/opt/rk3576/models/yolo26n-rk3576-mixed-384-head/model.rknn"})
        artifacts.append(digest(name));
    QJsonObject tracing;
    for (const auto* name : {"/sys/kernel/btf/vmlinux",
                             "/sys/kernel/tracing/events/sched/sched_switch/id",
                             "/sys/kernel/tracing/events/v4l2/vb2_v4l2_buf_done/id"})
        tracing[name] = QFileInfo::exists(path(name));
    const QJsonObject result{
        {"schema", 1}, {"sampled_at_utc", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {"scope", "read-only sequential snapshot; not throughput, visual acceptance or eBPF qualification"},
        {"kernel_release", text("/proc/sys/kernel/osrelease")},
        {"boot_id", text("/proc/sys/kernel/random/boot_id")},
        {"cpu_online", text("/sys/devices/system/cpu/online")},
        {"cpufreq", policies()}, {"isp", isp()}, {"artifacts", artifacts},
        {"processes", processes()}, {"trace_interfaces_present", tracing}};
    std::cout << QJsonDocument(result).toJson(QJsonDocument::Indented).constData();
}
