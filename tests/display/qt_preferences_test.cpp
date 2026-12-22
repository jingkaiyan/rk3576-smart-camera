#include "qt_preferences.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QLockFile>
#include <QTextStream>
#include <QThread>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

QByteArray read(const QString& path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "Read fixture failed");
    return file.readAll();
}

void raw(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "Write fixture failed");
    require(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
                && file.write(bytes) == bytes.size(),
            "Private fixture failed");
}

void wait(rkrobot::QtPreferences& preferences)
{
    QElapsedTimer deadline;
    deadline.start();
    while (preferences.busy() && deadline.elapsed() < 5000)
    {
        preferences.poll();
        QThread::msleep(5);
    }
    require(!preferences.busy(), "Preference writer timed out");
}
} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    if (argc != 2)
    {
        return 2;
    }
    try
    {
        QDir directory(QString::fromLocal8Bit(argv[1]));
        require(directory.isAbsolute() && QDir().mkpath(directory.absolutePath()),
                "Output missing");
        const auto path = directory.filePath("preferences.json");
        const auto malformed = directory.filePath("malformed.json");
        require(
            rkrobot::load_preferences(directory.filePath("missing/subdir/preferences.json")).status
                    == "Missing"
                && !QDir(directory.filePath("missing")).exists(),
            "Missing load created directories");
        rkrobot::UserPreferences values;
        values.source = "camera";
        values.camera_profile = "4k";
        values.publish_url = "srt://127.0.0.1:19857?mode=caller";
        values.bitrate = 4000000;
        values.gop = 60;
        values.rotation = 270;
        values.mirrored = true;
        values.roi = {.25, .2, .5, .5};
        require(rkrobot::write_preferences(path, values) == "Saved", "Initial save failed");
        auto loaded = rkrobot::load_preferences(path);
        require(loaded.status == "Loaded" && loaded.values.source == "camera" && loaded.schema == 2
                    && loaded.values.camera_profile == "4k"
                    && loaded.values.publish_url == values.publish_url && loaded.values.gop == 60
                    && loaded.values.rotation == 270 && loaded.values.mirrored
                    && loaded.values.roi.width == .5,
                "Round trip changed values");
        const auto original = read(path);
        auto legacy = QJsonDocument::fromJson(original).object();
        legacy.insert("schema", 1);
        legacy.remove("camera_profile");
        const auto legacy_bytes = QJsonDocument(legacy).toJson();
        raw(malformed, legacy_bytes);
        const auto migrated = rkrobot::load_preferences(malformed);
        require(migrated.status == "Loaded" && migrated.schema == 1
                    && migrated.values.camera_profile == "1080p" && read(malformed) == legacy_bytes,
                "Legacy load changed bytes or did not use the validated default");
        require(rkrobot::write_preferences(malformed, migrated.values) == "Saved"
                    && rkrobot::load_preferences(malformed).schema == 2,
                "Explicit legacy save did not upgrade schema");
        require(!original.contains("microphone") && !original.contains("auto_start"),
                "Runtime flags persisted");
        auto invalid = values;
        invalid.roi.width = std::numeric_limits<double>::quiet_NaN();
        require(rkrobot::write_preferences(path, invalid) == "Invalid" && read(path) == original,
                "Invalid save replaced good config");
        invalid = values;
        invalid.rotation = 45;
        require(!rkrobot::validate_preferences(invalid), "Invalid rotation accepted");
        auto object = QJsonDocument::fromJson(original).object();
        object.insert("schema", 3);
        raw(malformed, QJsonDocument(object).toJson());
        require(rkrobot::load_preferences(malformed).status == "Invalid", "Future schema accepted");
        for (const auto& bad : {QJsonValue("4k ! injected"), QJsonValue(4), QJsonValue()})
        {
            object = QJsonDocument::fromJson(original).object();
            object.insert("camera_profile", bad);
            raw(malformed, QJsonDocument(object).toJson());
            require(rkrobot::load_preferences(malformed).status == "Invalid",
                    "Invalid profile schema accepted");
        }
        object = QJsonDocument::fromJson(original).object();
        object.remove("camera_profile");
        raw(malformed, QJsonDocument(object).toJson());
        require(rkrobot::load_preferences(malformed).status == "Invalid",
                "Missing v2 profile accepted");
        object = QJsonDocument::fromJson(original).object();
        object.insert("microphone", true);
        raw(malformed, QJsonDocument(object).toJson());
        require(rkrobot::load_preferences(malformed).status == "Invalid", "Task flag accepted");
        raw(malformed, original.left(original.size() / 2));
        require(rkrobot::load_preferences(malformed).status == "Invalid",
                "Truncated JSON accepted");
        raw(malformed, QByteArray(8193, ' '));
        require(rkrobot::load_preferences(malformed).status == "Invalid",
                "Oversize config accepted");
        raw(malformed, original);
        require(QFile::setPermissions(malformed,
                                      QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                          | QFileDevice::ReadOther),
                "Permission fixture failed");
        require(rkrobot::load_preferences(malformed).status == "Unavailable",
                "Public config accepted");
        const auto link = directory.filePath("config-link.json");
        QFile::remove(link);
        require(QFile::link(path, link), "Symlink fixture failed");
        require(rkrobot::load_preferences(link).status == "Unavailable"
                    && rkrobot::write_preferences(link, values) == "Unavailable"
                    && read(path) == original,
                "Symlink config was followed");

        struct stat metadata
        {
        };

        require(::stat(path.toLocal8Bit().constData(), &metadata) == 0
                    && (metadata.st_mode & 0777) == 0600,
                "Config permissions incorrect");
        rkrobot::QtPreferences adapter;
        auto overridden = loaded;
        overridden.values.camera_profile = "1080p";
        adapter.configure(path, overridden, true);
        require(adapter.values().value("camera_profile").toString() == "4k",
                "CLI override was incorrectly reported as persisted");
        adapter.configure(path, loaded, true);
        values.gop = 30;
        values.camera_profile = "1080p";
        require(adapter.save(values) && !adapter.save(values), "Save queue was not bounded");
        wait(adapter);
        require(adapter.report().value("status") == "Saved"
                    && rkrobot::load_preferences(path).values.gop == 30
                    && adapter.values().value("camera_profile").toString() == "1080p",
                "Async save failed");
        {
            QLockFile lock(path + ".lock");
            require(lock.tryLock(0), "Lease fixture failed");
            const auto before = read(path);
            values.gop = 15;
            values.camera_profile = "4k";
            require(adapter.save(values), "Locked save not submitted");
            wait(adapter);
            require(adapter.report().value("status") == "Locked" && read(path) == before
                        && adapter.values().value("gop").toInt() == 30
                        && adapter.values().value("camera_profile").toString() == "1080p",
                    "Locked writer replaced committed values");
        }
        auto network = values;
        network.source = "network";
        network.gop = 60;
        network.input_url = "srt://127.0.0.1:19990?mode=caller";
        require(rkrobot::validate_preferences(network), "Valid network preferences rejected");
        require(rkrobot::write_preferences(directory.filePath("network.json"), network) == "Saved",
                "Network restart fixture failed");
        network.input_url = "srt://127.0.0.1:19990";
        require(!rkrobot::validate_preferences(network), "Ambiguous SRT mode accepted");
        adapter.configure({}, loaded, false);
        require(!adapter.save(values), "Disabled preferences wrote a file");
        values.gop = 60;
        require(rkrobot::write_preferences(path, values) == "Saved", "Final fixture failed");
        QTextStream(stdout) << "PREFERENCES_CONTRACT_PASS "
                               "roundtrip/schema/atomicity/permissions/lease/async/opt-out\n";
        return 0;
    }
    catch (const std::exception& failure)
    {
        QTextStream(stderr) << failure.what() << '\n';
        return 1;
    }
}
