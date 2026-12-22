#include "qt_media_test_receiver.hpp"
#include "shared_video_encoder.hpp"
#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_interaction_controller.hpp"
#include "gst_mpp_backend.hpp"
#include <QGuiApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <atomic>
#include <stdexcept>
#include <string>
#include <utility>

namespace
{
void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

using rkrobot::test::Receiver;
} // namespace

int main(int argc, char** argv)
{
    if ((argc != 3 && argc != 4) || (QString(argv[1]) != "camera" && QString(argv[1]) != "test")
        || (argc == 4 && (QString(argv[3]) != "--microphone" || QString(argv[1]) != "camera")))
    {
        return 2;
    }
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    if (qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "drm")
    {
        format.setAlphaBufferSize(8);
    }
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    rkrobot::ensure_mpp_color_backend();
    const bool audio_mode = argc == 4;
    rkrobot::QtVideoSession session(QString::fromLocal8Bit(argv[1]));
    const auto profile = qEnvironmentVariable("RKROBOT_TEST_CONCURRENT_PROFILE", "720p");
    const bool shared_h265 = QString(argv[1]) == "camera"
                             && (profile == "1080p60" || profile == "4k60");
    if (QString(argv[1]) == "camera")
    {
        session.configure_camera_profile("4k");
        require(!session.concurrent_encoding_allowed(), "Unqualified 4K concurrency was admitted");
        require(profile == "720p" || profile == "1080p" || profile == "1080p60" || profile == "4k60",
                "Unsupported concurrent test profile");
        session.configure_camera_profile(profile);
    }
    require(session.concurrent_encoding_allowed(), "Qualified input rejected concurrency");
    session.configure_recording(QString::fromLocal8Bit(argv[2]), audio_mode);
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    auto* interaction = qobject_cast<rkrobot::QtInteractionController*>(session.interaction());
    require(recording && publisher && interaction, "Controllers unavailable");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML load failed");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Preview surface missing");
    session.attach(window, surface);
    const auto publish_endpoint = QStringLiteral("srt://127.0.0.1:19857?mode=caller&latency=80");
    Receiver receiver;
    receiver.start();
    const int minimum_overlap_frames = profile == "4k60" ? 600 : 20;
    unsigned publish_bitrate = profile == "4k60" ? 16000000 : 1200000;
    const bool fresh_record_first = qEnvironmentVariableIsSet("RKROBOT_TEST_FRESH_RECORD_FIRST");
    std::weak_ptr<rkrobot::SharedVideoEncoder> encoder_owner;
    int stage = 0;
    bool completed = false;
    QString failure;
    QJsonObject checkpoints;
    unsigned first_received_video = 0, first_received_audio = 0;
    QElapsedTimer deadline;
    deadline.start();
    std::weak_ptr<rkrobot::SharedAudioSource> owner;
    qint64 encoded_mark = 0;
    qulonglong publish_mark = 0, preview_mark = 0;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                require(deadline.elapsed() < 40000, "Concurrent operation deadline exceeded");
                require(session.phase() != "Error" && recording->phase() != "Error"
                            && publisher->phase() != "Error",
                        "Media controller failed");
                if (publisher->phase() == "Publishing" && receiver.active())
                {
                    receiver.check();
                }
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10)
                {
                    if (fresh_record_first)
                    {
                        interaction->request("RecordingStart");
                        stage = 10;
                    }
                    else
                    {
                        session.startPublishing(publish_endpoint, publish_bitrate, 30, audio_mode);
                        stage = 1;
                    }
                }
                else if (stage == 10 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 20)
                {
                    const auto bitrate = recording->encoding_bitrate();
                    require(bitrate != publish_bitrate,
                            "Fresh recording must use its own initial bitrate");
                    session.startPublishing(publish_endpoint, publish_bitrate, 30, audio_mode);
                    require(publisher->phase() == "Error" && !publisher->active(),
                            "Mismatched shared encoding bitrate was silently accepted");
                    auto* panel = window->findChild<QObject*>("publishPanel");
                    require(panel && panel->property("runtimeBitrate").toUInt() == bitrate
                                && panel->property("runtimeGop").toUInt() == 30,
                            "QML did not select the active shared encoder parameters");
                    publish_bitrate = bitrate;
                    session.startPublishing(publish_endpoint, publish_bitrate, 30, audio_mode);
                    stage = 1;
                }
                else if (stage == 1 && publisher->phase() == "Publishing" && receiver.video > 5
                         && receiver.audio > 0)
                {
                    if (!recording->active())
                    {
                        interaction->request("RecordingStart");
                    }
                    require(recording->active(),
                            "Unified recording action rejected active publish");
                    stage = 2;
                }
                else if (stage == 2 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt()
                                >= minimum_overlap_frames
                         && (profile != "4k60" || receiver.video >= 580))
                {
                    require(recording->shared_audio(audio_mode)
                                    == publisher->shared_audio(audio_mode)
                                && recording->shared_audio(audio_mode),
                            "First-started audio owner was not reused");
                    owner = recording->shared_audio(audio_mode);
                    if (shared_h265)
                    {
                        require(recording->shared_video_encoder()
                                    && recording->shared_video_encoder()
                                           == publisher->shared_video_encoder(),
                                "H265 owner was not shared");
                        encoder_owner = recording->shared_video_encoder();
                        require(
                            recording->encoding_bitrate() == publish_bitrate,
                            "Effective shared encoding bitrate differs from the accepted value");
                    }
                    require(!recording->shared_audio(!audio_mode)
                                && !publisher->shared_audio(!audio_mode),
                            "Incompatible MIC/silence mode was offered for reuse");
                    require(
                        session.report().value("shared_video_subscribers").toInt()
                            >= (shared_h265
                                    ? 2
                                    : 3),
                        "Preview, recording and publish did not share capture");
                    checkpoints.insert("publish_then_record", session.report());
                    first_received_video = receiver.video;
                    first_received_audio = receiver.audio;
                    if (qEnvironmentVariableIsSet("RKROBOT_TEST_CLOSE_BOTH"))
                    {
                        session.shutdown();
                        require(!recording->active() && !publisher->active() && owner.expired(),
                                "Closing concurrent tasks retained audio or a task");
                        require(session.report().value("shared_video_subscribers").toInt() == 0,
                                "Closing concurrent tasks retained a video subscription");
                        completed = true;
                        stage = 8;
                        app.quit();
                        return;
                    }
                    encoded_mark = recording->report().value("encoded_video_buffers").toInt();
                    publisher->stop();
                    stage = 3;
                }
                else if (stage == 3 && !publisher->active()
                         && recording->report().value("encoded_video_buffers").toInt()
                                > encoded_mark + 20)
                {
                    require(recording->phase() == "Recording" && !owner.expired(),
                            "Stopping publisher stopped recording audio");
                    checkpoints.insert("record_survived_publish_stop", session.report());
                    receiver.restart();
                    session.startPublishing(publish_endpoint, publish_bitrate, 30, audio_mode);
                    stage = 4;
                }
                else if (stage == 4 && publisher->phase() == "Publishing" && receiver.video > 5
                         && receiver.audio > 0)
                {
                    require(publisher->shared_audio(audio_mode)
                                == recording->shared_audio(audio_mode),
                            "Reverse-order audio reuse failed");
                    require(publisher->report().value("audio_owner_reused").toBool(),
                            "Publisher recreated its audio owner");
                    checkpoints.insert("record_then_publish", session.report());
                    publish_mark = publisher->video_buffers();
                    recording->stop();
                    stage = 5;
                }
                else if (stage == 5 && recording->phase() == "Completed"
                         && publisher->video_buffers() > publish_mark + 20)
                {
                    require(!owner.expired(), "Stopping recorder stopped publishing audio");
                    require(recording->report().value("timestamp_errors").toInt() == 0,
                            "Recording timestamps regressed");
                    checkpoints.insert("publish_survived_record_stop", session.report());
                    preview_mark = session.rendered_frames();
                    publisher->stop();
                    stage = 6;
                }
                else if (stage == 6 && !publisher->active()
                         && session.rendered_frames() > preview_mark + 15)
                {
                    require(owner.expired(), "Audio owner survived its final consumer");
                    require(encoder_owner.expired(), "H265 encoder survived its final consumer");
                    require(session.report().value("source_instances").toInt() == 1,
                            "Capture source was reopened");
                    checkpoints.insert("preview_survived_both_stops", session.report());
                    session.stop();
                    stage = 7;
                }
                else if (stage == 7 && session.phase() == "Idle")
                {
                    const auto report = session.report();
                    require(report.value("shared_video_subscribers").toInt() == 0,
                            "Video consumer survived stop");
                    require(report.value("camera_format_restored").toBool(),
                            "Capture state was not restored");
                    completed = true;
                    app.quit();
                }
            }
            catch (const std::exception& error)
            {
                failure = QString::fromUtf8(error.what());
                app.exit(1);
            }
        });
    timer.start(20);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const auto code = app.exec();
    session.shutdown();
    receiver.stop();
    const QJsonObject report{{"completed", completed},
                             {"fresh_record_first", fresh_record_first},
                             {"encoder_owner_released", encoder_owner.expired()},
                             {"first_received_video", static_cast<int>(first_received_video)},
                             {"first_received_audio", static_cast<int>(first_received_audio)},
                             {"last_received_video", static_cast<int>(receiver.video.load())},
                             {"last_received_audio", static_cast<int>(receiver.audio.load())},
                             {"stage", stage},
                             {"failure", failure},
                             {"checkpoints", checkpoints},
                             {"final", session.report()}};
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return code == 0 && completed ? 0 : 1;
}
