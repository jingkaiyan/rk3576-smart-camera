#include "qt_preferences.hpp"
#include "media_stream.hpp"
#include "shared_video_source.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLockFile>
#include <QSaveFile>
#include <cmath>
#include <chrono>
#include <stdexcept>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rkrobot
{
namespace
{
constexpr qint64 maximum_size = 8192;

void require(bool valid)
{
    if (!valid)
    {
        throw std::invalid_argument("Invalid preference schema");
    }
}

void keys(const QJsonObject& object, std::initializer_list<const char*> names)
{
    require(object.size() == static_cast<int>(names.size()));
    for (const auto* name : names)
    {
        require(object.contains(name));
    }
}

QString string(const QJsonValue& value)
{
    require(value.isString());
    return value.toString();
}

double number(const QJsonValue& value)
{
    require(value.isDouble() && std::isfinite(value.toDouble()));
    return value.toDouble();
}

int integer(const QJsonValue& value, int minimum, int maximum)
{
    const auto result = number(value);
    require(result >= minimum && result <= maximum && std::floor(result) == result);
    return static_cast<int>(result);
}

QJsonObject encode(const UserPreferences& value)
{
    return {
        {"schema", 2},
        {"camera_profile", value.camera_profile},
        {"source", value.source},
        {"input_url", value.input_url},
        {"publish",
         QJsonObject{{"url", value.publish_url}, {"bitrate", value.bitrate}, {"gop", value.gop}}},
        {"roi",
         QJsonObject{{"x", value.roi.x},
                     {"y", value.roi.y},
                     {"width", value.roi.width},
                     {"height", value.roi.height}}},
        {"display", QJsonObject{{"rotation", value.rotation}, {"mirrored", value.mirrored}}}};
}

UserPreferences decode(const QJsonObject& object)
{
    const int schema = integer(object.value("schema"), 1, 2);
    if (schema == 1)
    {
        keys(object, {"schema", "source", "input_url", "publish", "roi", "display"});
    }
    else
    {
        keys(object,
             {"schema", "source", "input_url", "publish", "roi", "display", "camera_profile"});
    }
    require(object.value("publish").isObject() && object.value("roi").isObject()
            && object.value("display").isObject());
    const auto publish = object.value("publish").toObject();
    const auto roi = object.value("roi").toObject();
    const auto display = object.value("display").toObject();
    keys(publish, {"url", "bitrate", "gop"});
    keys(roi, {"x", "y", "width", "height"});
    keys(display, {"rotation", "mirrored"});
    UserPreferences value;
    if (schema == 2)
    {
        value.camera_profile = string(object.value("camera_profile"));
    }
    value.source = string(object.value("source"));
    value.input_url = string(object.value("input_url"));
    value.publish_url = string(publish.value("url"));
    value.bitrate = integer(publish.value("bitrate"), 100000, 20000000);
    value.gop = integer(publish.value("gop"), 1, 300);
    value.roi = {number(roi.value("x")),
                 number(roi.value("y")),
                 number(roi.value("width")),
                 number(roi.value("height"))};
    value.rotation = integer(display.value("rotation"), 0, 270);
    require(display.value("mirrored").isBool());
    value.mirrored = display.value("mirrored").toBool();
    require(validate_preferences(value));
    return value;
}

void validate_endpoint(const QString& endpoint, StreamDirection direction)
{
    StreamOptions options;
    options.direction = direction;
    options.endpoint = endpoint.toStdString();
    validate_stream_options(options);
}
} // namespace

bool validate_preferences(const UserPreferences& value)
{
    try
    {
        require(value.source == "camera" || value.source == "test" || value.source == "network");
        camera_profile(value.camera_profile.toStdString());
        require(value.rotation >= 0 && value.rotation <= 270 && value.rotation % 90 == 0);
        require(value.bitrate >= 100000 && value.bitrate <= 20000000 && value.gop >= 1
                && value.gop <= 300);
        RoiMonitor region;
        require(region.configure(value.roi));
        if (value.source == "network")
        {
            validate_endpoint(value.input_url, StreamDirection::Pull);
        }
        else
        {
            require(value.input_url.isEmpty());
        }
        if (!value.publish_url.isEmpty())
        {
            validate_endpoint(value.publish_url, StreamDirection::Publish);
        }
        return true;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

PreferenceLoad load_preferences(const QString& path)
{
    PreferenceLoad result;
    if (!QDir::isAbsolutePath(path))
    {
        result.status = "Invalid";
        return result;
    }
    const QFileInfo info(path);
    if (info.isSymLink())
    {
        result.status = "Unavailable";
        return result;
    }
    if (!info.exists())
    {
        return result;
    }

    struct stat metadata
    {
    };

    if (::lstat(path.toLocal8Bit().constData(), &metadata) != 0 || !S_ISREG(metadata.st_mode)
        || metadata.st_uid != ::geteuid() || (metadata.st_mode & 0077) != 0)
    {
        result.status = "Unavailable";
        return result;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        result.status = "Unavailable";
        return result;
    }
    if (file.size() > maximum_size)
    {
        result.status = "Invalid";
        return result;
    }
    const auto data = file.read(maximum_size + 1);
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(data, &error);
    try
    {
        require(data.size() <= maximum_size && error.error == QJsonParseError::NoError
                && document.isObject());
        result.values = decode(document.object());
        result.stored_camera_profile = result.values.camera_profile;
        result.schema = document.object().value("schema").toInt();
        result.status = "Loaded";
    }
    catch (const std::exception&)
    {
        result.status = "Invalid";
    }
    return result;
}

QString write_preferences(const QString& path, const UserPreferences& value)
{
    if (!QDir::isAbsolutePath(path) || !validate_preferences(value))
    {
        return "Invalid";
    }
    const auto data = QJsonDocument(encode(value)).toJson(QJsonDocument::Indented);
    if (data.size() > maximum_size)
    {
        return "Invalid";
    }
    const auto directory = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(directory) || ::chmod(directory.toLocal8Bit().constData(), 0700) != 0)
    {
        return "Unavailable";
    }
    QLockFile lease(path + ".lock");
    if (!lease.tryLock(0))
    {
        return "Locked";
    }
    const QFileInfo target(path);
    if (target.isSymLink() || (target.exists() && !target.isFile()))
    {
        return "Unavailable";
    }
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)
        || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        || file.write(data) != data.size() || !file.flush() || ::fsync(file.handle()) != 0
        || !file.commit())
    {
        return "Unavailable";
    }
    const int fd = ::open(directory.toLocal8Bit().constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const bool durable = fd >= 0 && ::fsync(fd) == 0;
    if (fd >= 0)
    {
        ::close(fd);
    }
    return durable ? "Saved" : "DurabilityUnknown";
}

QtPreferences::QtPreferences(QObject* parent)
    : QObject(parent)
{
}

QtPreferences::~QtPreferences()
{
    close();
}

void QtPreferences::configure(QString path, const PreferenceLoad& initial, bool enabled)
{
    if (busy())
    {
        throw std::logic_error("Preferences save is active");
    }
    require(validate_preferences(initial.values));
    path_ = std::move(path);
    values_ = initial.values;
    if (initial.status == "Loaded" && !initial.stored_camera_profile.isEmpty())
    {
        values_.camera_profile = initial.stored_camera_profile;
    }
    committed_schema_ = initial.schema;
    enabled_ = enabled;
    status_ = enabled ? initial.status : "Disabled";
    emit changed();
}

bool QtPreferences::save(UserPreferences value)
{
    if (!enabled_ || busy())
    {
        return false;
    }
    if (!validate_preferences(value))
    {
        status_ = "Invalid";
        ++errors_;
        emit changed();
        return false;
    }
    pending_ = value;
    status_ = "Saving";
    try
    {
        saving_ = std::async(std::launch::async,
                             [path = path_, value]
                             {
                                 try
                                 {
                                     return write_preferences(path, value);
                                 }
                                 catch (const std::exception&)
                                 {
                                     return QString("Unavailable");
                                 }
                             });
    }
    catch (const std::exception&)
    {
        status_ = "Unavailable";
        ++errors_;
        emit changed();
        return false;
    }
    emit changed();
    return true;
}

void QtPreferences::poll()
{
    if (!busy() || saving_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    {
        return;
    }
    status_ = saving_.get();
    if (status_ == "Saved" || status_ == "DurabilityUnknown")
    {
        values_ = pending_;
        committed_schema_ = 2;
        ++saved_;
    }
    if (status_ != "Saved")
    {
        ++errors_;
    }
    emit changed();
}

void QtPreferences::reject_input()
{
    if (!busy())
    {
        status_ = "InputBusy";
        emit changed();
    }
}

void QtPreferences::close()
{
    if (busy())
    {
        saving_.wait();
        poll();
    }
}

bool QtPreferences::enabled() const
{
    return enabled_;
}

bool QtPreferences::busy() const
{
    return saving_.valid();
}

QString QtPreferences::detail() const
{
    if (status_ == "Saving")
    {
        return QStringLiteral("正在后台保存配置…");
    }
    if (status_ == "Saved")
    {
        return QStringLiteral("配置已保存，下次启动恢复参数");
    }
    if (status_ == "Loaded")
    {
        if (committed_schema_ == 1)
        {
            return QStringLiteral("已导入旧配置，保存后升级格式；任务仍需手动启动");
        }
        return QStringLiteral("已恢复参数，任务保持手动启动");
    }
    if (status_ == "Missing")
    {
        return QStringLiteral("尚无配置文件，使用默认参数");
    }
    if (status_ == "Disabled")
    {
        return QStringLiteral("本轮禁用配置读写");
    }
    if (status_ == "Locked")
    {
        return QStringLiteral("配置被其他实例占用，未保存");
    }
    if (status_ == "InputBusy")
    {
        return QStringLiteral("当前输入未稳定，未保存，请完成切换或恢复输入后再试");
    }
    if (status_ == "DurabilityUnknown")
    {
        return QStringLiteral("文件已替换，但目录同步失败，请核对");
    }
    return QStringLiteral("配置无效或不可读写；未自动覆盖原文件");
}

QVariantMap QtPreferences::values() const
{
    return {{"publish_url", values_.publish_url},
            {"bitrate", values_.bitrate},
            {"gop", values_.gop},
            {"camera_profile", values_.camera_profile}};
}

QJsonObject QtPreferences::report() const
{
    return {{"status", status_},
            {"enabled", enabled_},
            {"busy", busy()},
            {"saved", static_cast<int>(saved_)},
            {"errors", static_cast<int>(errors_)},
            {"schema", 2},
            {"committed_schema", committed_schema_},
            {"camera_profile", values_.camera_profile},
            {"addresses_exported", false},
            {"task_flags_persisted", false}};
}
} // namespace rkrobot
