#include "qt_recording_controller.hpp"
#include "qt_recording_playback.hpp"
#include "qt_video_session.hpp"
#include "recording_catalog.hpp"
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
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
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!done())
    {
        QCoreApplication::processEvents();
        require(std::chrono::steady_clock::now() < deadline, "replay test deadline exceeded");
        std::this_thread::sleep_for(10ms);
    }
}

QQuickItem* row_button(QQuickItem* parent, const QString& name)
{
    if (parent->objectName() == "playRecordingButton"
        && parent->property("recordingArtifact").toString() == name)
    {
        return parent;
    }
    for (auto* item : parent->childItems())
    {
        if (auto* found = row_button(item, name))
        {
            return found;
        }
    }
    return nullptr;
}

unsigned movie_fds(const fs::path& root)
{
    unsigned count = 0;
    for (const auto& entry : fs::directory_iterator("/proc/self/fd"))
    {
        std::error_code error;
        const auto target = fs::read_symlink(entry.path(), error).string();
        if (!error && target.find(root.string()) == 0 && target.find(".mp4") != std::string::npos)
        {
            ++count;
        }
    }
    return count;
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
        require(argc == 2 || argc == 4,
                "Usage: qt_recording_playback_test NEW_DIRECTORY [FIXTURE.mp4 VIDEO_FRAMES]");
        const auto root = fs::absolute(argv[1]);
        const auto media = root / "media";
        require(!fs::exists(root), "test output must be fresh");
        fs::create_directories(media);
        ::chmod(root.c_str(), 0700);
        ::chmod(media.c_str(), 0700);
        QString fixture_artifact;
        unsigned fixture_frames = 0;
        if (argc == 4)
        {
            fixture_artifact = "recording-fixture-1.mp4";
            fixture_frames = std::stoul(argv[3]);
            require(fixture_frames > 0, "fixture frame count must be positive");
            fs::copy_file(argv[2], media / fixture_artifact.toStdString());
            rkrobot::RecordingCatalog catalog(media);
            until([&] { return catalog.snapshot().phase == "Ready"; });
            require(catalog.index_committed(fixture_artifact.toStdString()),
                    "fixture indexing rejected");
            until([&] { return catalog.snapshot().pending == 0; });
        }
        rkrobot::QtVideoSession session("test");
        QObject::connect(&session, &rkrobot::QtVideoSession::failed, &session, [&]
        {
            std::cerr << "preview failure="
                      << QJsonDocument(session.report()).toJson(QJsonDocument::Compact).constData()
                      << '\n';
        });
        session.configure_recording(QString::fromStdString(media.string()), false);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording, "recording controller missing");
        auto* playback = recording->playback_controller();
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML load failed");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        require(window, "window missing");
        window->showNormal();
        window->resize(1024, 600);
        auto* surface = window->findChild<QQuickItem*>("videoSurface");
        require(surface, "preview surface missing");
        session.attach(window, surface);
        session.start();
        until(
            [&]
            {
                return session.phase() == "Playing" && session.rendered_frames() >= 10;
            });
        QJsonObject sample;
        QString artifact = fixture_artifact;
        if (artifact.isEmpty())
        {
            session.startRecording();
            until(
                [&]
                {
                    return recording->phase() == "Recording" || recording->phase() == "Error";
                });
            require(recording->phase() == "Recording", "sample recording failed");
            const auto began = session.rendered_frames();
            until(
                [&]
                {
                    return session.rendered_frames() >= began + 65;
                });
            recording->stop();
            until(
                [&]
                {
                    return !recording->active() && !recording->catalog_busy();
                });
            require(recording->phase() == "Completed", "sample not committed");
            sample = recording->report();
            artifact = recording->artifact();
        }
        else
        {
            sample = {{"encoded_video_buffers", int(fixture_frames)},
                      {"source", "external hardware-encoded synthetic fixture"}};
        }
        const auto path = media / artifact.toStdString();
        QJsonArray cases;
        window->setProperty("recordingsOpen", true);
        QQuickItem* button = nullptr;
        until(
            [&]
            {
                button = row_button(window->contentItem(), artifact);
                return button && button->isEnabled();
            });
        const auto preview_before = session.rendered_frames();
        require(QMetaObject::invokeMethod(button, "clicked"), "row play button unavailable");
        until(
            [&]
            {
                return playback->phase() == "Playing" || playback->phase() == "Error";
            });
        require(playback->phase() == "Playing", qPrintable(playback->detail()));
        until(
            [&]
            {
                return playback->report()["video_buffers"].toInt() >= 6;
            });
        const auto image = window->grabWindow();
        require(image.save(QString::fromStdString((root / "playing.png").string())),
                "playback screenshot failed");
        unsigned saturated = 0;
        for (int y = 120; y < 420; y += 4)
        {
            for (int x = 140; x < 880; x += 4)
            {
                const auto color = image.pixelColor(x, y);
                if (color.red() - color.blue() > 100 || color.green() - color.red() > 100
                    || color.blue() - color.green() > 100)
                {
                    ++saturated;
                }
            }
        }
        require(saturated > 100, "GPU playback screenshot contained no decoded colour bars");
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Completed", qPrintable(playback->detail()));
        require(playback->report()["video_buffers"].toInt()
                    == sample["encoded_video_buffers"].toInt(),
                "playback lost decoded video frames");
        cases.push_back(QJsonObject{{"case", "natural-eos"}, {"playback", playback->report()}});
        require(session.rendered_frames() > preview_before + 20 && movie_fds(root) == 0,
                "preview stalled or movie FD leaked after EOS");
        auto start = [&]
        {
            session.playRecording(artifact);
        };
        auto playing = [&]
        {
            until(
                [&]
                {
                    return playback->phase() == "Playing" || playback->phase() == "Error";
                });
            require(playback->phase() == "Playing", qPrintable(playback->detail()));
        };
        start();
        playing();
        auto* stop_button = window->findChild<QObject*>("stopRecordingPlaybackButton");
        require(stop_button && QMetaObject::invokeMethod(stop_button, "clicked"),
                "stop playback button unavailable");
        require(playback->phase() == "Stopped" && movie_fds(root) == 0, "active stop failed");
        cases.push_back(QJsonObject{{"case", "active-stop"}, {"playback", playback->report()}});
        start();
        playback->stop();
        const auto cancelled_at = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= cancelled_at + 10;
            });
        require(playback->phase() == "Stopped" && movie_fds(root) == 0,
                "late opened file resurrected cancelled playback");
        cases.push_back(QJsonObject{{"case", "opening-cancel"}, {"playback", playback->report()}});
        fs::rename(path, root / "held.mp4");
        start();
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Error" && movie_fds(root) == 0, "missing file was played");
        cases.push_back(QJsonObject{{"case", "missing-file"}, {"playback", playback->report()}});
        {
            std::ofstream substitute(path);
            substitute << "substituted identity";
        }
        start();
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Error" && playback->report()["video_buffers"].toInt() == 0,
                "substituted file reached the decoder");
        cases.push_back(QJsonObject{{"case", "changed-file"}, {"playback", playback->report()}});
        fs::remove(path);
        fs::rename(root / "held.mp4", path);
        const auto bad = root / "corrupt";
        fs::create_directory(bad);
        ::chmod(bad.c_str(), 0700);
        const std::string invalid = "recording-corrupt-1.mp4";
        {
            std::ofstream file(bad / invalid);
            file << "invalid mp4 fixture";
        }
        {
            rkrobot::RecordingCatalog catalog(bad);
            until(
                [&]
                {
                    return catalog.snapshot().phase == "Ready";
                });
            require(catalog.index_committed(invalid), "corrupt fixture indexing rejected");
            until(
                [&]
                {
                    return catalog.snapshot().pending == 0;
                });
        }
        session.configure_recording(QString::fromStdString(bad.string()), false);
        until(
            [&]
            {
                return !recording->catalog_busy();
            });
        session.playRecording(QString::fromStdString(invalid));
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Error" && movie_fds(root) == 0, "bad container not rejected");
        cases.push_back(
            QJsonObject{{"case", "invalid-container"}, {"playback", playback->report()}});
        session.configure_recording(QString::fromStdString(media.string()), false);
        until(
            [&]
            {
                return !recording->catalog_busy();
            });
        for (unsigned i = 0; i < 5; ++i)
        {
            start();
            playing();
            playback->stop();
            require(movie_fds(root) == 0, "movie descriptor leaked during repeated playback");
        }
        start();
        until(
            [&]
            {
                return !playback->active();
            });
        require(playback->phase() == "Completed", "playback did not recover after faults");
        cases.push_back(QJsonObject{{"case", "recovered-eos"}, {"playback", playback->report()}});
        require(movie_fds(root) == 0, "movie FD remained after recovery");
        auto* close_button = window->findChild<QObject*>("closeRecordingPlaybackButton");
        require(close_button && QMetaObject::invokeMethod(close_button, "clicked"),
                "return directory button unavailable");
        require(!window->property("recordingPlaybackOpen").toBool()
                    && window->property("recordingsOpen").toBool(),
                "return directory failed");
        window->setProperty("recordingsOpen", false);
        const auto restored_at = session.rendered_frames();
        until(
            [&]
            {
                return session.rendered_frames() >= restored_at + 12;
            });
        require(window->grabWindow().save(QString::fromStdString((root / "preview.png").string())),
                "restored preview screenshot unavailable");
        session.shutdown();
        const QJsonObject report{{"passed", true},
                                 {"sample", sample},
                                 {"cases", cases},
                                 {"session", session.report()},
                                 {"saturated_pixels", int(saturated)},
                                 {"remaining_movie_fds", int(movie_fds(root))},
                                 {"camera_opened", false},
                                 {"microphone_opened", false}};
        std::ofstream output(root / "result.json");
        output << QJsonDocument(report).toJson(QJsonDocument::Compact).constData() << '\n';
        require(bool(output), "replay report unavailable");
        std::cout
            << "PASS: GPU/AAC replay, EOS, stop, cancellation, identity and decoder recovery\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
