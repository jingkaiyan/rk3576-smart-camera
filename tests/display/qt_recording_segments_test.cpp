#include "qt_recording_controller.hpp"
#include "qt_recording_export.hpp"
#include "qt_video_session.hpp"
#include <QGuiApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <gst/gst.h>
#include <sys/stat.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

template <class Predicate> void until(Predicate done)
{
    const auto end = std::chrono::steady_clock::now() + 15s;
    while (!done())
    {
        QCoreApplication::processEvents();
        require(std::chrono::steady_clock::now() < end, "Qt export test deadline exceeded");
        std::this_thread::sleep_for(10ms);
    }
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    try
    {
        require(argc == 2 || argc == 3, "Usage: qt_recording_segments_test NEW_DIRECTORY");
        const auto root = fs::absolute(argv[1]);
        const auto media = root / "media";
        require(!fs::exists(root), "test output must be fresh");
        fs::create_directories(media);
        ::chmod(root.c_str(), 0700);
        ::chmod(media.c_str(), 0700);
        rkrobot::QtVideoSession session(argc == 3 ? "camera" : "test");
        if (argc == 3)
        {
            session.configure_camera_profile("1080p60");
        }
        session.configure_recording(QString::fromStdString(media.string()), false);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording, "recording controller missing");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML load failed");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        require(window, "window missing");
        window->showNormal();
        window->resize(1024, 600);
        session.attach(window, window->findChild<QQuickItem*>("videoSurface"));
        session.start();
        until(
            [&]
            {
                return session.phase() == "Playing" && session.rendered_frames() >= 10;
            });
        if (argc == 3)
        {
            // The sensor/ISP initially varies exposure cadence. Do not retimestamp
            // those real frames; measure steady 60fps only after six seconds of preview.
            until(
                [&]
                {
                    return session.rendered_frames() >= 360;
                });
        }
        auto* policy = window->findChild<QObject*>("recordingPolicyButton");
        auto* panel = window->findChild<QObject*>("recordingPolicyPanel");
        auto* toggle = window->findChild<QObject*>("continuousRecordingToggle");
        auto* seconds = window->findChild<QObject*>("recordingSegmentSeconds");
        auto* apply = window->findChild<QObject*>("applyRecordingPolicyButton");
        require(policy && panel && toggle && seconds && apply, "policy UI missing");
        require(!recording->continuous() && !recording->retention_enabled(), "unsafe defaults");
        require(QMetaObject::invokeMethod(policy, "clicked"), "policy open");
        require(QMetaObject::invokeMethod(toggle, "clicked"), "continuous toggle");
        seconds->setProperty("text", "2");
        require(QMetaObject::invokeMethod(apply, "clicked"), "apply policy");
        require(recording->continuous() && recording->segment_seconds() == 2
                    && !recording->retention_enabled() && !panel->property("visible").toBool(),
                "policy did not apply");
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Error"
                       || recording->report()["segments_completed"].toInt() >= 3;
            });
        require(recording->phase() != "Error", recording->detail().toUtf8().constData());
        require(!recording->set_recording_policy(false, 3, false, 2, 0), "active policy changed");
        recording->stop();
        until(
            [&]
            {
                return !recording->active() && !recording->catalog_busy();
            });
        require(recording->phase() == "Completed", recording->detail().toUtf8().constData());
        const auto continuous = recording->report();
        require(continuous["segments_completed"].toInt() >= 4, "segment count");
        require(continuous["retention_removed"].toInt() == 0, "cleanup without consent");
        window->setProperty("recordingsOpen", true);
        window->grabWindow().save(QString::fromStdString((root / "segments.png").string()));
        // Same directory, explicit circular consent; retain at most two completed files.
        require(QMetaObject::invokeMethod(policy, "clicked"), "policy reopen");
        auto* cleanup = window->findChild<QObject*>("retentionRecordingToggle");
        auto* keep = window->findChild<QObject*>("recordingRetentionFiles");
        auto* age = window->findChild<QObject*>("recordingRetentionDays");
        require(cleanup && keep && age, "retention UI missing");
        require(QMetaObject::invokeMethod(cleanup, "clicked"), "consent toggle");
        keep->setProperty("text", "2");
        window->grabWindow().save(QString::fromStdString((root / "policy.png").string()));
        age->setProperty("text", "0");
        require(QMetaObject::invokeMethod(apply, "clicked"), "retention apply");
        require(recording->retention_enabled() && recording->retention_files() == 2,
                "retention consent missing");
        window->setProperty("recordingsOpen", false);
        // Preserve first-run evidence within test-only copies, outside managed namespace.
        const auto archive = root / "continuous-proof";
        fs::create_directory(archive);
        for (const auto item : continuous["segments"].toArray())
        {
            const auto name = item.toObject()["artifact"].toString().toStdString();
            fs::copy_file(media / name, archive / name);
        }
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Error"
                       || recording->report()["segments_completed"].toInt() >= 3;
            });
        require(recording->phase() != "Error", recording->detail().toUtf8().constData());
        recording->stop();
        until(
            [&]
            {
                return !recording->active() && !recording->catalog_busy();
            });
        require(recording->phase() == "Completed", recording->detail().toUtf8().constData());
        const auto circular = recording->report();
        require(circular["segments_completed"].toInt() >= 4
                    && circular["retention_removed"].toInt() >= 5
                    && circular["catalog"].toObject()["ready"].toInt() == 2,
                "circular retention count failed");
        // Subsequent single-file recording still works, and changing directories revokes purge.
        session.configure_recording(QString::fromStdString((root / "switched").string()), false);
        require(!recording->retention_enabled(), "directory change retained purge authority");
        require(recording->set_recording_policy(false, 30, false, 20, 7), "single mode restore");
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Recording" || recording->phase() == "Error";
            });
        require(recording->phase() == "Recording", "single mode recovery start");
        const auto began = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() > began + 30;
            });
        recording->stop();
        until(
            [&]
            {
                return !recording->active() && !recording->catalog_busy();
            });
        require(recording->phase() == "Completed", "single mode recovery finish");
        const auto single = recording->report();
        session.shutdown();
        const QJsonObject result{{"passed", true},
                                 {"continuous", continuous},
                                 {"circular", circular},
                                 {"single", single},
                                 {"session", session.report()},
                                 {"camera_opened", argc == 3},
                                 {"microphone_opened", false}};
        std::ofstream output(root / "result.json");
        output << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << '\n';
        require(bool(output), "report write");
        std::cout << "PASS Qt continuous segments, circular policy, revoke and single recovery\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
