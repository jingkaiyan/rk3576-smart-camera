#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include <QGuiApplication>
#include <QJsonDocument>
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

void require(bool ok, const char* detail)
{
    if (!ok)
    {
        throw std::runtime_error(detail);
    }
}

template <class Predicate> void until(Predicate done)
{
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!done())
    {
        QCoreApplication::processEvents();
        require(std::chrono::steady_clock::now() < deadline, "Qt budget test deadline exceeded");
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
    QGuiApplication application(argc, argv);
    gst_init(nullptr, nullptr);
    try
    {
        require(argc == 2, "Usage: qt_storage_budget_test NEW_PRIVATE_DIRECTORY");
        const auto directory = fs::absolute(argv[1]);
        require(!fs::exists(directory), "output must be fresh");
        fs::create_directories(directory);
        ::chmod(directory.c_str(), 0700);
        const auto fixture = directory / "recording-fixture-1-1.mp4";
        {
            std::ofstream file(fixture);
            file << std::string(64, 'x');
        }
        rkrobot::QtVideoSession session("test");
        session.configure_recording(
            QString::fromStdString(directory.string()), false, 64u * 1024 * 1024);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording != nullptr, "recording controller unavailable");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML failed to load");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
        auto* status = window ? window->findChild<QObject*>("mediaStatus") : nullptr;
        require(surface && status, "QML surface/status unavailable");
        session.attach(window, surface);
        session.start();
        until(
            [&]
            {
                return session.phase() == "Playing" && session.rendered_frames() >= 10;
            });
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Error";
            });
        require(recording->failure_reason() == "storage_quota" && recording->artifact().isEmpty(),
                "Qt quota rejection not classified");
        until(
            [&]
            {
                return status->property("text").toString().startsWith("录像存储配额已达上限");
            });
        const auto denied = recording->report();
        const auto denied_text = status->property("text").toString();
        const auto frames = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= frames + 12;
            });
        session.configure_recording(
            QString::fromStdString(directory.string()), false, 128u * 1024 * 1024);
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Recording" || recording->phase() == "Error";
            });
        require(recording->phase() == "Recording",
                "recording did not recover after budget increase");
        const auto began = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= began + 30;
            });
        recording->stop();
        until(
            [&]
            {
                return !recording->active();
            });
        require(recording->phase() == "Completed", "recovered recording did not commit");
        until(
            [&]
            {
                return recording->report().value("catalog").toObject().value("pending").toInt()
                       == 0;
            });
        require(recording->report().value("catalog").toObject().value("ready").toInt() == 1,
                "successful retry not indexed");
        require(fs::file_size(fixture) == 64, "existing fixture was modified");
        session.shutdown();
        QJsonObject report{{"passed", true},
                           {"quota_rejection", denied},
                           {"quota_status_text", denied_text},
                           {"recovered", recording->report()},
                           {"session", session.report()}};
        const auto data = QJsonDocument(report).toJson(QJsonDocument::Compact);
        std::ofstream result(directory / "result.json");
        result << data.constData() << '\n';
        require(bool(result), "Qt budget report unavailable");
        std::cout << data.constData() << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
