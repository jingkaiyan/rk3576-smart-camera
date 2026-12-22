#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include "event_recording.hpp"
#include <array>
#include <thread>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QQuickItem>
#include <QSurfaceFormat>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QDir>
#include <QTextStream>
#include <gst/gst.h>
#include <csignal>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void stop(int)
{
    interrupted = 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 5)
    {
        return 2;
    }
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    format.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    std::signal(SIGTERM, stop);
    std::signal(SIGINT, stop);
    const QDir directory(QString::fromLocal8Bit(argv[1]));
    if (!directory.isAbsolute() || !QDir().mkpath(directory.absolutePath()))
    {
        return 2;
    }
    rkrobot::QtVideoSession session("camera");
    const QString mode = argc == 5 ? QString::fromLocal8Bit(argv[4]) : QString{};
    const bool cluster = mode == "cluster-policy";
    const bool memory_cycle = mode == "pool-memory";
    const bool pool_audit = mode == "pool-raw" || mode == "pool-encode" || memory_cycle || cluster;
    session.configure_camera_profile(pool_audit && !cluster ? "4k60" : "1080p60");
    if (cluster) session.configure_snapshot(directory.absolutePath());
    session.configure_recording(directory.absolutePath(), false);
    session.configure_detection(QString::fromLocal8Bit(argv[2]), "split", "auto");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    auto* window = engine.rootObjects().isEmpty()
                       ? nullptr
                       : qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    if (!surface)
    {
        return 1;
    }
    session.attach(window, surface);
    QElapsedTimer elapsed;
    elapsed.start();
    QJsonArray samples;
    const bool field_test = argc == 5 && QString::fromLocal8Bit(argv[4]) == "field-acceptance";
    const bool automatic_only = field_test || (argc == 5 && QString::fromLocal8Bit(argv[4]) == "automatic-only");
    const bool capture_only = argc == 5 && QString::fromLocal8Bit(argv[4]) == "scene-capture";
    const bool playback_only = argc == 5 && QString::fromLocal8Bit(argv[4]) == "playback";
    const bool fast_person_test = automatic_only && qEnvironmentVariableIntValue("RKROBOT_FAST_PERSON") == 1;
    if (fast_person_test)
        session.setEventRecordingPolicy(5, 15, true, false);
    unsigned storage_transition = 0;
    bool audit_ready = false, audit_recording_started = false, snapshot_requested = false;
    bool browse_started = false, play_requested = false;
    qint64 playback_started_ms = 0;
    const bool slow_writer = argc == 5 && QString::fromLocal8Bit(argv[4]) == "slow";
    const bool full_storage = argc == 5 && QString::fromLocal8Bit(argv[4]) == "retention-full";
    const bool expect_failure = slow_writer || full_storage;
    if (full_storage)
    {
        const auto path = directory.filePath("events").toStdString();
        {
            rkrobot::EventClipStore seed(path, {});
        }
        rkrobot::detail::CatalogStore catalog(path);
        catalog.set_protected("recording-event-fixture-1.mp4", true);
        catalog.set_protected("recording-event-fixture-2.mp4", true);
        rkrobot::EventRecordingPolicy policy;
        policy.keep_files = 2;
        policy.record_person = false;
        policy.record_motion = false;
        session.configure_event_backend(policy, {});
    }
    if (slow_writer)
    {
        rkrobot::EventRecordingPolicy policy;
        policy.ring_bytes = policy.queue_bytes = 2 * 1024 * 1024;
        session.configure_event_backend(policy,
                                        [](const char* stage)
                                        {
                                            if (std::string(stage) == "write")
                                            {
                                                std::this_thread::sleep_for(
                                                    std::chrono::milliseconds(150));
                                            }
                                        });
    }
    qint64 fault_observed_ms = 0;
    bool armed = false, marked_first = false, marked_second = false, publishing = false;
    qint64 last_sample = 0;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            const auto ms = elapsed.elapsed();
            if (pool_audit && !audit_ready && session.phase() == "Playing")
            {
                session.toggleDetection();
                audit_ready = true;
            }
            if (cluster && audit_ready && !snapshot_requested && ms >= 5000) {
                session.takeSnapshot();
                snapshot_requested = true;
            }
            const std::array<qint64, 6> storage_times{7000, 15000, 26000, 34000, 45000, 53000};
            if (memory_cycle && audit_ready && storage_transition < storage_times.size()
                && ms >= storage_times[storage_transition])
            {
                if (storage_transition % 2 == 0)
                    session.startRecording();
                else
                    qobject_cast<rkrobot::QtRecordingController*>(session.recording())->stop();
                ++storage_transition;
            }
            if ((mode == "pool-encode" || cluster) && audit_ready && !audit_recording_started && ms >= 7000)
            {
                session.startRecording();
                audit_recording_started = true;
            }
            if (playback_only)
            {
                if (!browse_started && ms >= 1000)
                {
                    window->setProperty("eventRecordingsOpen", true);
                    session.searchEventRecordings("person", 24);
                    browse_started = true;
                }
                const auto view = QJsonObject::fromVariantMap(session.event_recording());
                const auto rows = view.value("recent").toArray();
                if (browse_started && !play_requested && !view.value("search_busy").toBool()
                    && view.value("search_filter") == "person" && !rows.isEmpty() && ms >= 2200)
                {
                    window->grabWindow().save(directory.filePath("events-panel.png"));
                    session.playEventRecording(
                        rows.first().toObject().value("artifact").toString());
                    window->setProperty("recordingPlaybackOpen", true);
                    play_requested = true;
                }
                const auto playback =
                    session.report().value("recording").toObject().value("playback").toObject();
                if (playback.value("phase") == "Playing" && !playback_started_ms)
                {
                    playback_started_ms = ms;
                }
                if (interrupted || ms >= 20000 || playback.value("phase") == "Error"
                    || (playback_started_ms && ms >= playback_started_ms + 5000
                        && playback.value("video_buffers").toInt() >= 200))
                {
                    app.quit();
                }
                return;
            }
            if (!pool_audit && !capture_only && !armed && ms >= 3500 && session.phase() == "Playing")
            {
                session.toggleEventRecording();
                armed = session.event_recording_enabled();
                if (armed)
                {
                    QTextStream(stdout) << "event_probe_armed=true\n" << Qt::flush;
                }
            }
            if ((armed || capture_only || cluster) && argc >= 4 && !publishing && ms >= 8000)
            {
                session.startPublishing(QString::fromLocal8Bit(argv[3]), 12000000, cluster ? 30 : 60, false);
                publishing = true;
            }
            if (armed && !automatic_only && !marked_first && ms >= 15000)
            {
                session.markEvent();
                marked_first = true;
            }
            if (armed && !automatic_only && !marked_second && ms >= 17000)
            {
                session.markEvent();
                marked_second = true;
            }
            const auto state = QJsonObject::fromVariantMap(session.event_recording());
            if (ms >= last_sample + 1000)
            {
                auto sample = session.report();
                sample["ms"] = ms;
                samples.append(sample);
                QTextStream(stdout)
                    << "event_sample="
                    << QJsonDocument(QJsonObject{{"ms", ms},
                                                 {"event_recording", state},
                                                 {"detection", sample.value("detection")},
                                                 {"received", sample.value("received_frames")},
                                                 {"rendered", sample.value("rendered_frames")}})
                           .toJson(QJsonDocument::Compact)
                    << Qt::endl;
                last_sample = ms;
            }
            if (expect_failure && (state.value("phase") == "Error" || state.value("storage_waiting").toBool())
                && !fault_observed_ms)
            {
                fault_observed_ms = ms;
            }
            if (interrupted || ms >= (memory_cycle ? 68000 : pool_audit ? 26000 : automatic_only ? 180000 : capture_only ? 135000 : 80000) || session.phase() == "Error"
                || (!expect_failure && state.value("phase") == "Error")
                || (expect_failure && fault_observed_ms && ms >= fault_observed_ms + 8000)
                || (!field_test && !expect_failure && ms >= 38000 && state.value("completed").toInt() >= 1
                    && (!fast_person_test || state.value("fast_person_confirmations").toInt() > 0)))
            {
                app.quit();
            }
        });
    timer.start(100);
    if (!playback_only)
    {
        QTimer::singleShot(750, &session, &rkrobot::QtVideoSession::start);
    }
    app.exec();
    auto before = session.report();
    before["probe_ms"] = elapsed.elapsed();
    before["fault_observed_ms"] = fault_observed_ms;
    session.shutdown();
    const auto final = session.report();
    QSaveFile output(directory.filePath("qt-event-results.json"));
    if (!output.open(QIODevice::WriteOnly))
    {
        return 1;
    }
    output.write(
        QJsonDocument(
            QJsonObject{{"samples", samples}, {"before_shutdown", before}, {"final", final}})
            .toJson());
    if (!output.commit())
    {
        return 1;
    }
    const auto events = before.value("event_recording").toObject();
    if (cluster) {
        const auto publisher = before.value("publisher").toObject();
        return before.value("errors").toInt() == 0
            && before.value("camera_pool").toObject().value("sequence_gaps").toInt() == 0
            && before.value("snapshot").toObject().value("completed").toInt() == 1
            && final.value("recording").toObject().value("completed").toInt() == 1
            && publisher.value("errors").toInt() == 0
            && publisher.value("video_buffers").toInt() > 100 ? 0 : 1;
    }
    if (capture_only || pool_audit)
        return before.value("errors").toInt() == 0 && before.value("rendered_frames").toInt() > 0 ? 0 : 1;
    if (playback_only)
    {
        const auto playback = before.value("recording").toObject().value("playback").toObject();
        return play_requested && playback.value("video_buffers").toInt() >= 200
                       && playback.value("decoder") == "mppvideodec"
                       && playback.value("file_open").toBool()
                   ? 0
                   : 1;
    }
    if (expect_failure)
    {
        return armed && fault_observed_ms && events.value("completed").toInt() == 0
                       && (full_storage ? events.value("storage_waiting").toBool()
                                        : events.value("error") == "event_writer_backpressure")
                       && before.value("errors").toInt() == 0
                   ? 0
                   : 1;
    }
    return armed && events.value("completed").toInt() >= 1
                   && events.value("error").toString().isEmpty()
                   && before.value("errors").toInt() == 0
               ? 0
               : 1;
}
