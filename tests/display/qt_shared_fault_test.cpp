#include <QFile>
#include <signal.h>
#include "qt_media_test_receiver.hpp"
#include "shared_video_encoder.hpp"
#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_interaction_controller.hpp"
#include "gst_mpp_backend.hpp"
#include <QGuiApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <array>
#include <fcntl.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <unistd.h>
#include <cerrno>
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
    if (QString(argv[1]) == "camera")
    {
        session.configure_camera_profile("4k");
        require(!session.concurrent_encoding_allowed(), "Unqualified 4K concurrency was admitted");
        const auto profile = qEnvironmentVariable("RKROBOT_TEST_CONCURRENT_PROFILE", "720p");
        require(profile == "720p" || profile == "1080p" || profile == "1080p60",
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
    require(QString(argv[1]) == "camera"
                && qEnvironmentVariable("RKROBOT_TEST_CONCURRENT_PROFILE") == "1080p60",
            "Fault acceptance requires the qualified real 1080p60 path");
    require(geteuid() != 0, "Permission acceptance must run as the board user");
    const QString root = QDir::cleanPath(QString::fromLocal8Bit(argv[2]));
    const QString normal = root + "/normal", readonly = root + "/readonly", full = root + "/full";

    struct statfs volume
    {
    };

    require(::statfs(full.toLocal8Bit().constData(), &volume) == 0 && volume.f_type == TMPFS_MAGIC
                && static_cast<unsigned long long>(volume.f_blocks) * volume.f_bsize
                       <= 2 * 1024 * 1024,
            "Storage fault requires a separate tmpfs of at most 2 MiB");
    require(QFileInfo(readonly).ownerId() == 0
                && ::access(readonly.toLocal8Bit().constData(), W_OK) != 0,
            "Permission fixture is not protected from the application user");
    const QString filler = full + "/exhaustion.bin";
    bool filler_owned = false;
    auto fill_volume = [&]()
    {
        const int fd = ::open(filler.toLocal8Bit().constData(),
                              O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                              0600);
        require(fd >= 0, "Cannot create owned tmpfs filler");
        filler_owned = true;
        std::array<char, 4096> block{};
        std::size_t written = 0;
        int failure = 0;
        for (;;)
        {
            const auto count = ::write(fd, block.data(), block.size());
            if (count < 0 && errno == EINTR)
            {
                continue;
            }
            if (count <= 0)
            {
                failure = errno;
                break;
            }
            written += static_cast<std::size_t>(count);
            if (written > 2 * 1024 * 1024)
            {
                break;
            }
        }
        ::close(fd);
        require(failure == ENOSPC && written <= 2 * 1024 * 1024,
                "Isolated volume did not produce real ENOSPC");
    };
    auto no_partial = [&](const QString& path)
    {
        return QDir(path).entryList({"*.partial"}, QDir::Files | QDir::Hidden).isEmpty();
    };
    session.configure_recording(normal, audio_mode);
    const auto endpoint = QStringLiteral("srt://127.0.0.1:19857?mode=caller&latency=80");
    Receiver receiver;
    receiver.start();
    int stage = 0, repeats = 0, recovery_attempts = 0;
    bool completed = false, recovering_seen = false, full_started = false;
    QString failure;
    QJsonArray recordings;
    QJsonObject checkpoints;
    QElapsedTimer elapsed, outage, recovery_deadline;
    elapsed.start();
    qint64 record_mark = 0, audio_mark = 0;
    qulonglong publish_mark = 0, receive_mark = 0, receive_audio_mark = 0;
    int completed_before_failure = 0;
    std::weak_ptr<rkrobot::SharedVideoEncoder> encoder;
    std::weak_ptr<rkrobot::SharedAudioSource> audio;
    auto healthy = [&]()
    {
        require(publisher->phase() == "Publishing" && session.phase() == "Playing",
                "Healthy publish or preview stopped");
        require(publisher->shared_video_encoder() == encoder.lock() && !encoder.expired(),
                "Shared H265 encoder was replaced");
        require(publisher->shared_audio(audio_mode) == audio.lock() && !audio.expired(),
                "Shared audio owner was replaced");
        require(session.report().value("source_instances").toInt() == 1,
                "Camera was reopened during a branch failure");
    };
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]()
        {
            try
            {
                require(elapsed.elapsed() < 110000,
                        "Shared fault acceptance exceeded its deadline");
                require(session.phase() != "Error" && publisher->phase() != "Error",
                        "Preview or publisher failed");
                require(recording->phase() != "Error" || stage == 6 || stage == 9 || stage == 10
                            || stage == 11,
                        "Recording failed outside the injected storage cases");
                if (receiver.active())
                {
                    receiver.check();
                }
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10)
                {
                    session.startPublishing(endpoint, 1200000, 30, audio_mode);
                    stage = 1;
                }
                else if (stage == 1 && publisher->phase() == "Publishing" && receiver.video > 30
                         && receiver.audio > 5)
                {
                    encoder = publisher->shared_video_encoder();
                    audio = publisher->shared_audio(audio_mode);
                    require(!encoder.expired() && !audio.expired(),
                            "Shared owners are unavailable");
                    interaction->request("RecordingStart");
                    stage = 2;
                }
                else if (stage == 2 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 100)
                {
                    record_mark = recording->report().value("encoded_video_buffers").toInt();
                    audio_mark = recording->report().value("encoded_audio_buffers").toInt();
                    recovery_attempts = publisher->report().value("attempts").toInt();
                    checkpoints.insert("before_network_cut", session.report());
                    receiver.stop();
                    outage.start();
                    stage = 3;
                }
                else if (stage == 3)
                {
                    recovering_seen |= publisher->phase() == "Recovering"
                                       || publisher->report().value("retries").toInt() > 0;
                    require(recording->phase() == "Recording",
                            "Network loss terminated the recording");
                    if (recovering_seen && outage.elapsed() >= 2500
                        && recording->report().value("encoded_video_buffers").toInt()
                               > record_mark + 120
                        && recording->report().value("encoded_audio_buffers").toInt()
                               > audio_mark + 80)
                    {
                        require(recording->shared_video_encoder() == encoder.lock(),
                                "Network outage replaced the file encoder");
                        checkpoints.insert("recording_during_network_cut", session.report());
                        receiver.restart();
                        recovery_deadline.start();
                        stage = 4;
                    }
                }
                else if (stage == 4)
                {
                    require(recovery_deadline.elapsed() < 20000,
                            "Publisher did not recover within its budget");
                    require(recording->phase() == "Recording",
                            "Recording ended before network recovery");
                    if (publisher->phase() == "Publishing" && receiver.video > 90
                        && receiver.audio > 10)
                    {
                        healthy();
                        require(publisher->report().value("attempts").toInt() > recovery_attempts,
                                "Recovery reused a failed publish attempt");
                        checkpoints.insert("network_recovered", session.report());
                        recording->stop();
                        stage = 5;
                    }
                }
                else if (stage == 5 && recording->phase() == "Completed")
                {
                    require(recording->report().value("pcm_input_buffers").toInt() > 0
                                && recording->report().value("pcm_gap_events").toInt() == 0
                                && recording->report().value("pcm_invalid_timestamps").toInt() == 0,
                            "Recording lost PCM before silence compensation");
                    require(recording->report()
                                    .value("shared_audio_delivery")
                                    .toObject()
                                    .value("queue_overflows")
                                    .toInt()
                                == 0,
                            "Shared PCM queue overflowed in normal fault recovery");
                    recordings.append(recording->report());
                    healthy();
                    publish_mark = publisher->video_buffers();
                    receive_mark = receiver.video;
                    receive_audio_mark = receiver.audio;
                    completed_before_failure = recording->report().value("completed").toInt();
                    session.configure_recording(readonly, audio_mode);
                    interaction->request("RecordingStart");
                    require(recording->phase() == "Error"
                                && recording->failure_reason() == "storage_unavailable",
                            "Unwritable directory did not produce a typed storage failure");
                    require(recording->artifact().isEmpty()
                                && recording->report().value("encoded_video_buffers").toInt() == 0,
                            "Directory failure exposed a stale artifact or counters");
                    checkpoints.insert("directory_denied", session.report());
                    stage = 6;
                }
                else if (stage == 6 && publisher->video_buffers() > publish_mark + 90
                         && receiver.video > receive_mark + 90
                         && receiver.audio > receive_audio_mark + 50)
                {
                    healthy();
                    require(recording->report().value("completed").toInt()
                                == completed_before_failure,
                            "Failed directory was counted as a saved recording");
                    session.configure_recording(normal, audio_mode);
                    interaction->request("RecordingStart");
                    stage = 7;
                }
                else if (stage == 7 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 90)
                {
                    recording->stop();
                    stage = 8;
                }
                else if (stage == 8 && recording->phase() == "Completed")
                {
                    require(recording->report().value("pcm_input_buffers").toInt() > 0
                                && recording->report().value("pcm_gap_events").toInt() == 0
                                && recording->report().value("pcm_invalid_timestamps").toInt() == 0,
                            "Recording lost PCM before silence compensation");
                    require(recording->report()
                                    .value("shared_audio_delivery")
                                    .toObject()
                                    .value("queue_overflows")
                                    .toInt()
                                == 0,
                            "Shared PCM queue overflowed in normal fault recovery");
                    recordings.append(recording->report());
                    healthy();
                    completed_before_failure = recording->report().value("completed").toInt();
                    session.configure_recording(full, audio_mode);
                    interaction->request("RecordingStart");
                    stage = 9;
                }
                else if (stage == 9)
                {
                    require(recording->phase() != "Error",
                            "Disk-full case failed before active recording");
                    if (recording->phase() == "Recording"
                        && recording->report().value("encoded_video_buffers").toInt() > 30)
                    {
                        checkpoints.insert("before_disk_full", session.report());
                        full_started = true;
                        publish_mark = publisher->video_buffers();
                        receive_mark = receiver.video;
                        receive_audio_mark = receiver.audio;
                        fill_volume();
                        stage = 10;
                    }
                }
                else if (stage == 10 && recording->phase() == "Error")
                {
                    require(full_started && recording->failure_reason() == "storage_full",
                            "Real ENOSPC was not classified as storage_full");
                    require(recording->artifact().isEmpty()
                                && recording->report().value("completed").toInt()
                                       == completed_before_failure,
                            "Disk-full file was advertised as saved");
                    require(recording->report().value("partial_cleanup").toString() == "removed"
                                && no_partial(full),
                            "Unpublished disk-full draft was retained");
                    require(QDir(full).entryList({"*.mp4"}, QDir::Files).isEmpty(),
                            "Disk-full case exposed a public MP4");
                    checkpoints.insert("disk_full_failed", session.report());
                    require(::unlink(filler.toLocal8Bit().constData()) == 0,
                            "Owned filler cleanup failed");
                    filler_owned = false;
                    stage = 11;
                }
                else if (stage == 11 && publisher->video_buffers() > publish_mark + 120
                         && receiver.video > receive_mark + 120
                         && receiver.audio > receive_audio_mark + 50)
                {
                    healthy();
                    session.configure_recording(normal, audio_mode);
                    interaction->request("RecordingStart");
                    stage = 12;
                }
                else if (stage == 12 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 90)
                {
                    recording->stop();
                    stage = 13;
                }
                else if (stage == 13 && recording->phase() == "Completed")
                {
                    require(recording->report().value("pcm_input_buffers").toInt() > 0
                                && recording->report().value("pcm_gap_events").toInt() == 0
                                && recording->report().value("pcm_invalid_timestamps").toInt() == 0,
                            "Recording lost PCM before silence compensation");
                    require(recording->report()
                                    .value("shared_audio_delivery")
                                    .toObject()
                                    .value("queue_overflows")
                                    .toInt()
                                == 0,
                            "Shared PCM queue overflowed in normal fault recovery");
                    recordings.append(recording->report());
                    healthy();
                    require(recording->failure_reason().isEmpty(),
                            "Previous storage error leaked into a successful recording");
                    require(no_partial(normal), "Successful recording left a draft");
                    if (++repeats < 3)
                    {
                        interaction->request("RecordingStart");
                        stage = 12;
                    }
                    else
                    {
                        checkpoints.insert("all_branches_recovered", session.report());
                        publisher->stop();
                        stage = 14;
                    }
                }
                else if (stage == 14 && !publisher->active())
                {
                    require(encoder.expired() && audio.expired(),
                            "Final shared owner survived all tasks");
                    session.stop();
                    stage = 15;
                }
                else if (stage == 15 && session.phase() == "Idle")
                {
                    require(session.report().value("shared_video_subscribers").toInt() == 0
                                && session.report().value("camera_format_restored").toBool(),
                            "Final source cleanup did not complete");
                    require(recordings.size() == 5, "Healthy artifact count differs from expected");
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
    timer.start(50);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const auto code = app.exec();
    session.shutdown();
    receiver.stop();
    if (filler_owned)
    {
        ::unlink(filler.toLocal8Bit().constData());
    }
    QJsonObject result{{"completed", completed},
                       {"protocol", "srt"},
                       {"failure", failure},
                       {"stage", stage},
                       {"elapsed_ms", elapsed.elapsed()},
                       {"network_recovery_seen", recovering_seen},
                       {"recordings", recordings},
                       {"checkpoints", checkpoints},
                       {"final", session.report()}};
    QTextStream(stdout) << QJsonDocument(result).toJson(QJsonDocument::Compact) << '\n';
    return code == 0 && completed ? 0 : 1;
}
