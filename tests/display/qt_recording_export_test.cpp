#include "qt_recording_controller.hpp"
#include "qt_recording_export.hpp"
#include "qt_video_session.hpp"
#include <QGuiApplication>
#include <QCryptographicHash>
#include <QFile>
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

QQuickItem* row_button(QQuickItem* parent, const QString& name)
{
    if (parent->objectName() == "exportRecordingButton"
        && parent->property("recordingArtifact").toString() == name)
    {
        return parent;
    }
    for (auto* child : parent->childItems())
    {
        if (auto* found = row_button(child, name))
        {
            return found;
        }
    }
    return nullptr;
}

QString hash(const fs::path& path)
{
    QFile input(QString::fromStdString(path.string()));
    require(input.open(QIODevice::ReadOnly), "hash input unavailable");
    QCryptographicHash checksum(QCryptographicHash::Sha256);
    require(checksum.addData(&input), "Qt hash failed");
    return checksum.result().toHex();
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
        require(argc == 2, "Usage: qt_recording_export_test NEW_DIRECTORY");
        const auto root = fs::absolute(argv[1]);
        const auto media = root / "media";
        require(!fs::exists(root), "test output must be fresh");
        fs::create_directories(media);
        ::chmod(root.c_str(), 0700);
        ::chmod(media.c_str(), 0700);
        rkrobot::QtVideoSession session("test");
        session.configure_recording(QString::fromStdString(media.string()), false);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording, "recording controller missing");
        auto* exporter = recording->export_controller();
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
        session.startRecording();
        until(
            [&]
            {
                return recording->phase() == "Recording" || recording->phase() == "Error";
            });
        require(recording->phase() == "Recording", "sample start failed");
        const auto began = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= began + 45;
            });
        recording->stop();
        until(
            [&]
            {
                return !recording->active() && !recording->catalog_busy();
            });
        require(recording->phase() == "Completed", "sample not committed");
        const auto sample = recording->report();
        const auto name = recording->artifact();
        const auto source = media / name.toStdString();
        const auto source_hash = hash(source);
        window->setProperty("recordingsOpen", true);
        QQuickItem* action = nullptr;
        until(
            [&]
            {
                action = row_button(window->contentItem(), name);
                return action && action->isEnabled();
            });
        require(QMetaObject::invokeMethod(action, "clicked"), "export row action unavailable");
        auto* field = window->findChild<QObject*>("recordingExportDirectory");
        auto* start = window->findChild<QObject*>("startRecordingExportButton");
        auto* cancel = window->findChild<QObject*>("cancelRecordingExportButton");
        auto* close = window->findChild<QObject*>("closeRecordingExportButton");
        require(field && start && cancel && close, "export dialog unavailable");
        auto submit = [&](const fs::path& destination)
        {
            require(field->setProperty("text", QString::fromStdString(destination.string())),
                    "directory field failed");
            require(QMetaObject::invokeMethod(start, "clicked"), "export start button failed");
        };
        submit(root / "exported");
        until(
            [&]
            {
                return !exporter->active();
            });
        require(exporter->phase() == "Completed", qPrintable(exporter->detail()));
        const auto completed = exporter->report();
        const fs::path output = completed["target"].toString().toStdString();
        require(hash(output) == source_hash && completed["sha256"].toString() == source_hash
                    && exporter->progress() == 1.0,
                "export hash or progress differs");
        require(
            window->grabWindow().save(QString::fromStdString((root / "completed.png").string())),
            "export screenshot failed");
        submit(root / "exported");
        until(
            [&]
            {
                return !exporter->active();
            });
        require(exporter->phase() == "Failed" && exporter->report()["reason"] == "target_exists"
                    && hash(output) == source_hash,
                "collision overwrote the exported file");
        const auto collision = exporter->report();
        submit(root / "cancelled");
        require(QMetaObject::invokeMethod(cancel, "clicked"), "cancel button unavailable");
        const auto stopped_at = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= stopped_at + 10 && !recording->catalog_busy();
            });
        require(exporter->phase() == "Cancelled"
                    && !fs::exists(root / "cancelled" / name.toStdString()),
                "late source open resurrected cancelled export");
        const auto cancelled = exporter->report();
        fs::rename(source, root / "held-original.mp4");
        {
            std::ofstream replacement(source);
            replacement << "unrelated replacement";
        }
        submit(root / "rejected");
        until(
            [&]
            {
                return !exporter->active();
            });
        require(exporter->phase() == "Failed" && !fs::exists(root / "rejected" / name.toStdString())
                    && fs::exists(root / "held-original.mp4"),
                "replacement was exported");
        const auto changed = exporter->report();
        fs::remove(source);
        fs::rename(root / "held-original.mp4", source);
        recording->refresh_recordings();
        until(
            [&]
            {
                return !recording->catalog_busy();
            });
        submit(root / "recovered");
        until(
            [&]
            {
                return !exporter->active();
            });
        require(exporter->phase() == "Completed"
                    && hash(exporter->target().toStdString()) == source_hash,
                "export did not recover after identity restoration");
        const auto recovered = exporter->report();
        fs::create_directory(root / "outside");
        fs::create_directory_symlink(root / "outside", root / "link");
        submit(root / "link");
        until(
            [&]
            {
                return !exporter->active();
            });
        require(exporter->phase() == "Failed" && fs::is_empty(root / "outside"),
                "directory symlink accepted");
        const auto linked = exporter->report();
        submit(root / "stale");
        session.configure_recording(QString::fromStdString((root / "empty").string()), false);
        const auto switched_at = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= switched_at + 10 && !exporter->active();
            });
        require(exporter->phase() == "Cancelled"
                    && !fs::exists(root / "stale" / name.toStdString()),
                "directory change failed to cancel old opening request");
        session.configure_recording(QString::fromStdString(media.string()), false);
        until(
            [&]
            {
                return !recording->catalog_busy();
            });
        require(QMetaObject::invokeMethod(close, "clicked"), "close export panel failed");
        require(!window->property("recordingExportOpen").toBool(), "export panel did not close");
        require(recording->request_delete(name) && recording->confirm_delete(),
                "source delete after export rejected");
        until(
            [&]
            {
                return !recording->catalog_busy();
            });
        require(recording->report()["catalog"].toObject()["delete_phase"] == "Completed"
                    && !fs::exists(source) && hash(output) == source_hash,
                "source lease leaked or export was damaged by source deletion");
        window->setProperty("recordingsOpen", false);
        session.shutdown();
        const QJsonObject result{{"passed", true},
                                 {"sample", sample},
                                 {"completed", completed},
                                 {"collision", collision},
                                 {"cancelled", cancelled},
                                 {"changed", changed},
                                 {"recovered", recovered},
                                 {"linked", linked},
                                 {"sha256", source_hash},
                                 {"source_deleted_after_export", true},
                                 {"stale_open_cancelled", true},
                                 {"session", session.report()},
                                 {"camera_opened", false},
                                 {"microphone_opened", false}};
        std::ofstream report(root / "result.json");
        report << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << '\n';
        require(bool(report), "export report failed");
        std::cout << "PASS: Qt export/hash, collision, opening cancel, identity recovery, "
                     "directory switch and source deletion\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
