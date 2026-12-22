#include "qt_recording_controller.hpp"
#include "qt_recording_playback.hpp"
#include "qt_video_session.hpp"
#include "recording_catalog.hpp"
#include "recording_artifact_name.hpp"
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <gst/gst.h>
#include <sqlite3.h>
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
        require(std::chrono::steady_clock::now() < end, "Qt delete test deadline exceeded");
        std::this_thread::sleep_for(10ms);
    }
}

QQuickItem* button(QQuickItem* parent, const QString& artifact)
{
    if (parent->objectName() == "deleteRecordingButton"
        && parent->property("recordingArtifact").toString() == artifact)
    {
        return parent;
    }
    for (auto* child : parent->childItems())
    {
        if (auto* found = button(child, artifact))
        {
            return found;
        }
    }
    return nullptr;
}

QJsonObject catalog(const rkrobot::QtRecordingController& controller)
{
    return controller.report()["catalog"].toObject();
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
        require(argc == 2, "Usage: qt_recording_delete_test NEW_DIRECTORY");
        const auto root = fs::absolute(argv[1]);
        const auto media = root / "media";
        require(!fs::exists(root), "test output must be fresh");
        fs::create_directories(media);
        ::chmod(root.c_str(), 0700);
        ::chmod(media.c_str(), 0700);
        rkrobot::QtVideoSession session("test");
        session.configure_recording(QString::fromStdString(media.string()), false);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording, "recording controller unavailable");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML load failed");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        require(window, "window unavailable");
        window->showNormal();
        window->resize(1024, 600);
        session.attach(window, window->findChild<QQuickItem*>("videoSurface"));
        session.start();
        until(
            [&]
            {
                return session.phase() == "Playing" && session.rendered_frames() >= 10;
            });
        auto record = [&]
        {
            session.startRecording();
            until(
                [&]
                {
                    return recording->phase() == "Recording" || recording->phase() == "Error";
                });
            require(recording->phase() == "Recording", "sample recording start failed");
            const auto started = session.rendered_frames();
            until(
                [&]
                {
                    return session.rendered_frames() >= started + 30;
                });
            recording->stop();
            until(
                [&]
                {
                    return !recording->active() && !recording->catalog_busy();
                });
            require(recording->phase() == "Completed", "sample was not committed");
            return recording->report();
        };
        const auto first = record();
        const auto second = record();
        const QString target = first["artifact"].toString();
        const QString retained = second["artifact"].toString();
        const auto path = media / target.toStdString();
        fs::copy_file(path, root / "deleted-sample-proof.mp4");
        window->setProperty("recordingsOpen", true);
        auto request = [&]
        {
            QQuickItem* action = nullptr;
            until(
                [&]
                {
                    action = button(window->contentItem(), target);
                    return action && action->isEnabled();
                });
            require(QMetaObject::invokeMethod(action, "clicked"), "delete row action unavailable");
            until(
                [&]
                {
                    return recording->delete_target() == target;
                });
        };
        auto* confirmation = window->findChild<QQuickItem*>("deleteRecordingConfirmation");
        auto* cancel = window->findChild<QObject*>("cancelDeleteRecordingButton");
        auto* confirm = window->findChild<QObject*>("confirmDeleteRecordingButton");
        require(confirmation && cancel && confirm, "confirmation UI unavailable");
        request();
        require(fs::exists(path) && catalog(*recording)["ready"].toInt() == 2,
                "selection deleted without confirmation");
        require(
            window->grabWindow().save(QString::fromStdString((root / "confirmation.png").string())),
            "confirmation screenshot failed");
        require(QMetaObject::invokeMethod(cancel, "clicked"), "cancel action failed");
        require(recording->delete_target().isEmpty() && fs::exists(path), "cancel removed media");
        auto* playback = recording->playback_controller();
        window->setProperty("recordingPlaybackOpen", true);
        session.playRecording(retained);
        until(
            [&]
            {
                return playback->phase() == "Playing" || playback->phase() == "Error";
            });
        require(playback->phase() == "Playing", "retained sample could not play");
        require(!recording->request_delete(retained), "playback deletion guard failed");
        playback->stop();
        window->setProperty("recordingPlaybackOpen", false);
        request();
        fs::rename(path, root / "held-original.mp4");
        {
            std::ofstream replace(path);
            replace << "unrelated replacement";
        }
        require(QMetaObject::invokeMethod(confirm, "clicked"), "confirm action failed");
        until(
            [&]
            {
                return !recording->catalog_busy()
                       && catalog(*recording)["delete_phase"] == "Rejected";
            });
        require(fs::exists(path) && fs::exists(root / "held-original.mp4"),
                "replacement was deleted");
        const auto changed = recording->report();
        fs::remove(path);
        fs::rename(root / "held-original.mp4", path);
        recording->refresh_recordings();
        until(
            [&]
            {
                return !recording->catalog_busy() && catalog(*recording)["ready"].toInt() == 2;
            });
        request();
        sqlite3* blocker = nullptr;
        require(sqlite3_open((media / ".recordings.sqlite3").c_str(), &blocker) == SQLITE_OK,
                "SQL lock fixture failed");
        require(sqlite3_exec(blocker, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
                "SQL lock acquisition failed");
        require(QMetaObject::invokeMethod(confirm, "clicked"), "locked confirm action failed");
        until(
            [&]
            {
                return !recording->catalog_busy()
                       && catalog(*recording)["delete_phase"] == "Rejected";
            });
        require(fs::exists(path), "SQL failure deleted media");
        const auto locked = recording->report();
        sqlite3_exec(blocker, "ROLLBACK", nullptr, nullptr, nullptr);
        sqlite3_close(blocker);
        recording->refresh_recordings();
        until(
            [&]
            {
                return !recording->catalog_busy() && catalog(*recording)["phase"] == "Ready";
            });
        request();
        require(QMetaObject::invokeMethod(confirm, "clicked"), "successful confirm action failed");
        until(
            [&]
            {
                return !recording->catalog_busy()
                       && catalog(*recording)["delete_phase"] == "Completed";
            });
        require(!fs::exists(path) && fs::exists(media / retained.toStdString())
                    && catalog(*recording)["ready"].toInt() == 1
                    && catalog(*recording)["deleted"].toInt() == 1,
                "delete result incorrect");
        require(!fs::exists(media / rkrobot::recording_delete_marker(target.toStdString())),
                "completed deletion left quarantine behind");
        const auto completed = recording->report();
        const auto before = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= before + 12;
            });
        require(window->grabWindow().save(QString::fromStdString((root / "deleted.png").string())),
                "deleted screenshot failed");
        window->setProperty("recordingPlaybackOpen", true);
        session.playRecording(retained);
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Completed", "delete damaged retained recording");
        window->setProperty("recordingPlaybackOpen", false);
        require(recording->request_delete(retained), "retained selection failed");
        session.configure_recording(QString::fromStdString((root / "empty").string()), false);
        require(recording->delete_target().isEmpty() && !recording->confirm_delete()
                    && fs::exists(media / retained.toStdString()),
                "directory switch kept stale confirmation");
        {
            rkrobot::RecordingCatalog restarted(media);
            const auto end = std::chrono::steady_clock::now() + 5s;
            while (restarted.snapshot().phase == "Starting")
            {
                require(std::chrono::steady_clock::now() < end, "restart timeout");
                std::this_thread::sleep_for(5ms);
            }
            const auto state = restarted.snapshot();
            require(state.ready == 1 && state.latest_artifact == retained.toStdString()
                        && state.pending_deletions == 0,
                    "restart resurrected deleted index");
        }
        session.configure_recording(QString::fromStdString(media.string()), false);
        until(
            [&]
            {
                return !recording->catalog_busy() && catalog(*recording)["ready"].toInt() == 1;
            });
        window->setProperty("recordingsOpen", false);
        session.shutdown();
        const QJsonObject result{{"passed", true},
                                 {"deleted_sample", first},
                                 {"retained_sample", second},
                                 {"changed_rejection", changed},
                                 {"locked_rejection", locked},
                                 {"completed", completed},
                                 {"session", session.report()},
                                 {"cancel_preserved_file", true},
                                 {"stale_confirmation_cleared", true},
                                 {"playback_protected", true},
                                 {"restart_ready", 1},
                                 {"camera_opened", false},
                                 {"microphone_opened", false}};
        std::ofstream output(root / "result.json");
        output << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << '\n';
        require(bool(output), "delete report failed");
        std::cout << "PASS: Qt confirmation/cancel, active playback, replacement/SQL rejection, "
                     "deletion and restart\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
