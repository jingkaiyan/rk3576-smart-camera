#include <csignal>
#include <cstdio>
#include <QtEndian>
#include <QProcess>
#include <QFileInfo>
#include "qt_media_test_receiver.hpp"
#include "shared_video_encoder.hpp"
#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_interaction_controller.hpp"
#include "gst_mpp_backend.hpp"
#include <QGuiApplication>
#include <QFile>
#include <QDir>
#include <QJsonArray>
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
#include <unistd.h>
#include <malloc.h>

namespace
{
void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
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
    if (qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "drm"
        || qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "auto")
    {
        format.setAlphaBufferSize(8);
    }
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    // EGLFS installs signal handlers during construction. Register afterwards.
    std::signal(SIGTERM, interrupt);
    std::signal(SIGINT, interrupt);
    gst_init(nullptr, nullptr);
    rkrobot::ensure_mpp_color_backend();
    if (QString(argv[1]) == "camera")
    {
        QFile encoders("/proc/mpp_service/rkvenc-core0/sessions-info");
        require(encoders.open(QIODevice::ReadOnly), "MPP encoder baseline is unavailable");
        require(!encoders.readAll().contains("RKVENC"),
                "Another MPP encoder is active; isolate the workload before benchmarking");
    }
    const bool audio_mode = argc == 4;
    const bool rate_baseline = qEnvironmentVariableIsSet("RKROBOT_SOAK_RATE_BASELINE");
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
    require(rate_baseline || session.concurrent_encoding_allowed(),
            "Qualified input rejected concurrency");
    session.configure_recording(QString::fromLocal8Bit(argv[2]), audio_mode);
    const auto detection_model = qEnvironmentVariable("RKROBOT_SOAK_DETECTION_MODEL");
    const bool cycle_detection = !detection_model.isEmpty();
    if (cycle_detection)
        session.configure_detection(detection_model, "split", "auto");
    QJsonArray detection_cycles;
    const bool cycle_publish = qEnvironmentVariableIsSet("RKROBOT_SOAK_RESTART_PUBLISH");
    require(!cycle_publish || cycle_detection, "Publish cycling requires detection observations");
    QJsonArray publish_gaps;
    qulonglong gap_preview = 0;
    int gap_detection = 0;

    const auto output = QFileInfo(QString::fromLocal8Bit(argv[2])).absolutePath();
    session.configure_task_journal(output + "/private/tasks.sqlite");
    session.configure_snapshot(output + "/snapshots");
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
    Receiver receiver(!cycle_detection);
    receiver.start();
    const bool high_rate = qEnvironmentVariable("RKROBOT_TEST_CONCURRENT_PROFILE") == "1080p60";
    const int minimum_tick_frames = high_rate ? 275 : 125;
    const int cycles = qEnvironmentVariableIntValue("RKROBOT_SOAK_CYCLES") > 0
                           ? qEnvironmentVariableIntValue("RKROBOT_SOAK_CYCLES")
                           : 15;
    require(cycles >= 1 && cycles <= 30, "Invalid soak cycle count");
    const int recording_ms = qEnvironmentVariableIntValue("RKROBOT_SOAK_RECORD_MS") > 0
                                 ? qEnvironmentVariableIntValue("RKROBOT_SOAK_RECORD_MS")
                                 : 18000;
    require(recording_ms >= 3000 && recording_ms <= 18000, "Invalid soak recording duration");
    GstElement* slow = nullptr;
    bool slow_rejected = false;
    qint64 slow_release_ms = -1;
    int stage = 0;
    int finished = 0;
    bool recording_window_ready = false;
    int recording_window_begin = 0;
    bool completed = false;
    bool cue_sent = false;
    QProcess cue;
    const QString cue_file = qEnvironmentVariable("RKROBOT_TEST_CLAP_CUE");
    if (!cue_file.isEmpty())
    {
        require(audio_mode && cycles == 1 && QFileInfo(cue_file).isFile(),
                "Clap capture requires one MIC recording and an existing cue file");
        QFile tone(cue_file);
        require(tone.open(QIODevice::ReadOnly), "Clap cue cannot be opened");
        const auto header = tone.read(44);
        const auto* data = reinterpret_cast<const uchar*>(header.constData());
        require(header.size() == 44 && header.mid(0, 4) == "RIFF" && header.mid(8, 8) == "WAVEfmt "
                    && qFromLittleEndian<quint32>(data + 16) == 16
                    && qFromLittleEndian<quint16>(data + 20) == 1
                    && qFromLittleEndian<quint16>(data + 22) == 2
                    && qFromLittleEndian<quint32>(data + 24) == 48000
                    && qFromLittleEndian<quint16>(data + 34) == 16,
                "Clap cue must be PCM16 stereo/48k to match the shared codec capture clock");
    }
    QString failure;
    const bool recover_storage = qEnvironmentVariableIsSet("RKROBOT_SOAK_RECOVER_STORAGE");
    QJsonArray recovered_failures;
    int known_audio_overflows = 0;
    qulonglong recovery_video = 0, recovery_preview = 0;
    QJsonArray recordings;
    QJsonArray resources;
    QElapsedTimer elapsed, phase_time, sample_time;
    elapsed.start();
    sample_time.start();
    std::weak_ptr<rkrobot::SharedAudioSource> owner;
    qulonglong previous_video = 0, previous_audio = 0, previous_preview = 0;
    QJsonObject baseline;

    auto resource_sample = [&]()
    {
        QFile status("/proc/self/status");
        require(status.open(QIODevice::ReadOnly), "Cannot observe process resources");
        QJsonObject sample;
        const auto lines = status.readAll().split('\n');
        for (const auto& line : lines)
        {
            if (line.startsWith("VmRSS:") || line.startsWith("Threads:"))
            {
                const auto values = line.simplified().split(' ');
                sample.insert(line.startsWith("VmRSS:") ? "rss_kib" : "threads",
                              values.at(1).toInt());
            }
        }
        sample.insert(
            "fds", QDir("/proc/self/fd").entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size());
        QJsonObject descriptors;
        for (const auto& entry :
             QDir("/proc/self/fd").entryList(QDir::AllEntries | QDir::NoDotAndDotDot))
        {
            const auto path = (QString("/proc/self/fd/") + entry).toLocal8Bit();
            char target[4096];
            const auto size = ::readlink(path.constData(), target, sizeof(target));
            if (size > 0)
            {
                descriptors.insert(entry, QString::fromLocal8Bit(target, size));
            }
        }
        int dma_fds = 0;
        for (const auto& value : descriptors)
        {
            if (value.toString().startsWith("/dmabuf:"))
            {
                ++dma_fds;
            }
        }
        sample.insert("dma_fds", dma_fds);
        sample.insert("other_fds", descriptors.size() - dma_fds);
        const auto heap = mallinfo2();
        sample.insert("heap_used_kib", static_cast<double>(heap.uordblks) / 1024);
        sample.insert("heap_free_kib", static_cast<double>(heap.fordblks) / 1024);
        sample.insert("fd_targets", descriptors);
        sample.insert("elapsed_ms", elapsed.elapsed());
        sample.insert("completed_recordings", finished);
        sample.insert("source_frames", session.report().value("shared_video_frames"));
        sample.insert("camera_rate", session.report().value("camera_rate"));
        sample.insert("preview_frames", static_cast<qint64>(session.rendered_frames()));
        sample.insert("published_frames", static_cast<qint64>(publisher->video_buffers()));
        sample.insert("received_frames", static_cast<int>(receiver.video.load()));
        sample.insert("recorded_frames", recording->report().value("encoded_video_buffers"));
        return sample;
    };
    auto verify_resources = [&](const QJsonObject& sample)
    {
        if (baseline.isEmpty())
        {
            return;
        }
        require(sample.value("rss_kib").toInt() <= baseline.value("rss_kib").toInt() + 16384,
                "Steady-state RSS grew by more than 16 MiB");
        require(sample.value("other_fds").toInt() <= baseline.value("other_fds").toInt() + 4,
                "Non-DMA file descriptors accumulated between recordings");
        require(sample.value("dma_fds").toInt() <= baseline.value("dma_fds").toInt() + 8,
                "DMA descriptors grew beyond one bounded capture pool");
        require(sample.value("threads").toInt() <= baseline.value("threads").toInt() + 2,
                "Threads accumulated between recordings");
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
                require(!interrupted, "Concurrent soak interrupted");
                require(elapsed.elapsed() < cycles * (recording_ms + 2000) + 60000
                                                + (recover_storage ? 30000 : 0),
                        "Concurrent soak exceeded its deadline");
                const bool recording_failed =
                    recording->phase() == "Failed" || recording->phase() == "Error";
                if (recording_failed && recover_storage && recovered_failures.isEmpty()
                    && (stage == 2 || stage == 3))
                {
                    const auto failed = recording->report();
                    require(failed.value("failure_reason") == "consumer_backpressure",
                            "Storage recovery encountered an unrelated recording failure");
                    require(failed.value("partial_cleanup") == "removed",
                            "Failed recording retained an incomplete output");
                    require(publisher->phase() == "Publishing",
                            "Storage failure interrupted publishing");
                    recovered_failures.append(failed);
                    known_audio_overflows = failed.value("shared_audio_delivery")
                                                .toObject()
                                                .value("queue_overflows")
                                                .toInt();
                    recovery_video = publisher->video_buffers();
                    recovery_preview = session.rendered_frames();
                    phase_time.restart();
                    stage = 10;
                }
                require(session.phase() != "Error" && publisher->phase() != "Error"
                            && session.phase() != "Failed" && publisher->phase() != "Failed"
                            && (!recording_failed || stage == 10),
                        "Media task failed during soak");
                receiver.check();
                if (slow)
                {
                    auto* bus = gst_element_get_bus(slow);
                    auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                    gst_object_unref(bus);
                    if (error)
                    {
                        GError* value = nullptr;
                        gst_message_parse_error(error, &value, nullptr);
                        const bool expected = value && value->domain == GST_RESOURCE_ERROR
                                              && value->code == GST_RESOURCE_ERROR_NO_SPACE_LEFT;
                        g_clear_error(&value);
                        gst_message_unref(error);
                        require(expected, "Unexpected encoded slow consumer error");
                        QElapsedTimer release;
                        release.start();
                        gst_element_set_state(slow, GST_STATE_NULL);
                        gst_object_unref(slow);
                        slow = nullptr;
                        slow_release_ms = release.elapsed();
                        slow_rejected = true;
                        require(slow_release_ms < 1000,
                                "Encoded slow consumer teardown exceeded one second");
                    }
                }
                if (stage >= 2 && stage <= 4 && sample_time.elapsed() >= 5000)
                {
                    require(receiver.video > previous_video + minimum_tick_frames
                                && receiver.audio > previous_audio + 50,
                            "Network audio/video stalled during recording lifecycle");
                    require(session.rendered_frames() > previous_preview
                                + (cycle_detection ? 0 : minimum_tick_frames),
                            "Local preview stalled during recording lifecycle");
                    previous_video = receiver.video;
                    previous_audio = receiver.audio;
                    previous_preview = session.rendered_frames();
                    resources.append(resource_sample());
                    // Transient test telemetry must not fsync the GUI thread.
                    // Publish by rename so readers still see a complete JSON document.
                    const auto progress_path = output + "/progress.json";
                    const auto pending_path = progress_path + ".next";
                    QFile progress(pending_path);
                    const auto bytes =
                        QJsonDocument(QJsonObject{{"elapsed_ms", elapsed.elapsed()},
                                                  {"stage", stage},
                                                  {"cycles", finished},
        {"publish_restart_enabled", cycle_publish},
        {"publish_gap_checks", publish_gaps},
        {"detection_cycles", detection_cycles},
                                                  {"received_video",
                                                   static_cast<qint64>(receiver.video.load())},
                                                  {"rendered_frames",
                                                   static_cast<qint64>(session.rendered_frames())}})
                            .toJson(QJsonDocument::Compact);
                    require(progress.open(QIODevice::WriteOnly | QIODevice::Truncate)
                                && progress.write(bytes) == bytes.size() && progress.flush(),
                            "Cannot write bounded soak progress");
                    progress.close();
                    require(std::rename(pending_path.toLocal8Bit().constData(),
                                        progress_path.toLocal8Bit().constData()) == 0,
                            "Cannot publish bounded soak progress");
                    sample_time.restart();
                }
                if (stage == 2 && !cue_sent && !cue_file.isEmpty()
                    && recording->phase() == "Recording"
                    && recording->report().value("encoded_video_buffers").toInt() >= 60
                    && recording->report().value("encoded_audio_buffers").toInt() >= 20)
                {
                    cue.start("/usr/bin/aplay",
                              {"-q", "-D", "hw:CARD=rockchipes8388,DEV=0", cue_file});
                    require(cue.waitForStarted(1000), "Clap capture cue could not start");
                    cue_sent = true;
                }
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10
                    && session.task_report()
                           .value("resources")
                           .toObject()
                           .value("admit_new")
                           .toBool())
                {
                    if (cycle_detection)
                        session.toggleDetection();
                    session.startPublishing(
                        publish_endpoint, high_rate ? 12000000 : 4000000, 30, audio_mode);
                    stage = 1;
                }
                else if (stage == 1 && publisher->phase() == "Publishing" && receiver.video > 10
                         && receiver.audio > 10)
                {
                    if (qEnvironmentVariableIsSet("RKROBOT_TEST_ENCODED_SLOW"))
                    {
                        auto encoder = publisher->shared_video_encoder();
                        require(static_cast<bool>(encoder), "Shared H265 producer unavailable");
                        slow = gst_parse_launch(
                            "appsrc name=encoded_camera is-live=true format=time block=false ! "
                            "appsink max-buffers=1 drop=false sync=false async=false",
                            nullptr);
                        require(slow, "Encoded slow target graph unavailable");
                        encoder->attach(slow);
                        require(gst_element_set_state(slow, GST_STATE_PLAYING)
                                    != GST_STATE_CHANGE_FAILURE,
                                "Encoded slow target failed to start");
                    }
                    previous_video = receiver.video;
                    previous_audio = receiver.audio;
                    previous_preview = session.rendered_frames();
                    owner = publisher->shared_audio(audio_mode);
                    require(!owner.expired(), "Publisher audio source missing");
                    phase_time.start();
                    sample_time.restart();
                    if (rate_baseline)
                    {
                        previous_video = receiver.video;
                        previous_preview = session.rendered_frames();
                        stage = 9;
                    }
                    else if (cycle_detection)
                    {
                        stage = 12;
                    }
                    else
                    {
                        interaction->request("RecordingStart");
                        stage = 2;
                    }
                }
                else if (stage == 2 && cycle_detection && !recording_window_ready)
                {
                    require(phase_time.elapsed() < 15000, "Recording startup produced no frames");
                    if (recording->phase() == "Recording"
                        && recording->report().value("encoded_video_buffers").toInt() >= 60)
                    {
                        recording_window_begin = recording->report().value("encoded_video_buffers").toInt();
                        recording_window_ready = true;
                        phase_time.restart();
                    }
                }
                else if (stage == 2 && recording->phase() == "Recording"
                         && phase_time.elapsed() >= recording_ms)
                {
                    require(recording->shared_audio(audio_mode) == owner.lock(),
                            "Recording reopened the audio source");
                    require(session.report().value("source_instances").toInt() == 1,
                            "Recording reopened the camera");
                    require(recording->report().value("encoded_video_buffers").toInt()
                                - (cycle_detection ? recording_window_begin : 0)
                                >= recording_ms * (high_rate ? 55 : 25) / 1000,
                            "Recording did not sustain video progress");
                    require(session.stop_media_task(rkrobot::TaskKind::Recording) == "Accepted",
                            "Unified recording stop rejected");
                    stage = 3;
                }
                else if (stage == 3 && recording->phase() == "Completed")
                {
                    const auto result = recording->report();
                    require(result.value("timestamp_errors").toInt() == 0,
                            "Recording timestamp error");
                    require(!owner.expired() && publisher->phase() == "Publishing",
                            "Recording stop disrupted publishing");
                    require(result.value("pcm_input_buffers").toInt() > 0
                                && result.value("pcm_gap_events").toInt() == 0
                                && result.value("pcm_invalid_timestamps").toInt() == 0,
                            "Long recording lost PCM before audio coverage");
                    require(result.value("shared_audio_delivery")
                                    .toObject()
                                    .value("queue_overflows")
                                    .toInt()
                                == known_audio_overflows,
                            "Long recording overflowed a shared PCM subscriber");
                    if (cycle_detection)
                    {
                        const auto detection = session.report().value("detection").toObject();
                        require(session.detecting() && detection.value("ready").toBool()
                                    && detection.value("frames").toInt() >= 6
                                    && detection.value("error").toString().isEmpty(),
                                "Detection did not resume during recording cycle");
                        detection_cycles.append(detection);
                        if (!cycle_publish)
                        {
                            session.toggleDetection();
                            require(!session.detecting(), "Detection stop did not complete");
                        }
                    }
                    recordings.append(result);
                    ++finished;
                    recording_window_ready = false;
                    phase_time.restart();
                    stage = 4;
                }
                else if (stage == 4 && phase_time.elapsed() >= 2000)
                {
                    // New tasks obey the same admission decision as the interactive UI.
                    if (!session.task_report()
                             .value("resources")
                             .toObject()
                             .value("admit_new")
                             .toBool())
                    {
                        require(phase_time.elapsed() < 15000,
                                "Resource admission did not recover between recordings");
                        return;
                    }
                    const auto sample = resource_sample();
                    if (finished == 3)
                    {
                        baseline = sample;
                    }
                    resources.append(sample);
                    if (finished >= 4)
                    {
                        verify_resources(sample);
                    }
                    if (finished == cycles)
                    {
                        require(session.stop_media_task(rkrobot::TaskKind::Publishing)
                                    == "Accepted",
                                "Unified publishing stop rejected");
                        stage = 5;
                    }
                    else
                    {
                        if (cycle_publish)
                        {
                            gap_preview = session.rendered_frames();
                            gap_detection = session.report().value("detection").toObject().value("frames").toInt();
                            require(session.stop_media_task(rkrobot::TaskKind::Publishing) == "Accepted",
                                    "Publish cycle stop rejected");
                            phase_time.restart();
                            stage = 13;
                        }
                        else if (cycle_detection)
                        {
                            session.toggleDetection();
                            phase_time.restart();
                            stage = 12;
                        }
                        else
                        {
                            interaction->request("RecordingStart");
                            require(recording->active(), "Repeated recording request rejected");
                            phase_time.restart();
                            stage = 2;
                        }
                    }
                }
                else if (stage == 13)
                {
                    require(phase_time.elapsed() < 15000, "Publishing did not stop between cycles");
                    if (!publisher->active() && phase_time.elapsed() >= 1000)
                    {
                        require(owner.expired(), "Publishing retained its audio source");
                        const auto detection = session.report().value("detection").toObject();
                        require(session.rendered_frames() > gap_preview + 15
                                    && detection.value("frames").toInt() > gap_detection + 10
                                    && detection.value("error").toString().isEmpty(),
                                "Publishing stop stalled local preview or inference");
                        publish_gaps.append(QJsonObject{
                            {"cycle", finished},
                            {"preview_progress", static_cast<qint64>(session.rendered_frames() - gap_preview)},
                            {"inference_progress", detection.value("frames").toInt() - gap_detection},
                            {"window_ms", phase_time.elapsed()}});
                        session.toggleDetection();
                        require(!session.detecting(), "Detection cycle stop failed");
                        receiver.start();
                        previous_video = previous_audio = 0;
                        previous_preview = session.rendered_frames();
                        session.toggleDetection();
                        session.startPublishing(publish_endpoint, high_rate ? 12000000 : 4000000,
                                                30, audio_mode);
                        sample_time.restart();
                        stage = 1;
                    }
                }
                else if (stage == 12)
                {
                    require(phase_time.elapsed() < 15000, "Detection restart did not become ready");
                    const auto detection = session.report().value("detection").toObject();
                    require(detection.value("error").toString().isEmpty(), "Detection restart failed");
                    if (detection.value("ready").toBool()
                        && detection.value("frames").toInt() >= 8)
                    {
                        interaction->request("RecordingStart");
                        require(recording->active(), "Recording rejected after detection ready");
                        phase_time.restart();
                        stage = 2;
                    }
                }
                else if (stage == 10)
                {
                    require(phase_time.elapsed() < 15000,
                            "Recording recovery did not regain resource admission");
                    if (phase_time.elapsed() >= 5000
                        && session.task_report()
                               .value("resources")
                               .toObject()
                               .value("admit_new")
                               .toBool())
                    {
                        require(publisher->phase() == "Publishing"
                                    && publisher->video_buffers() > recovery_video + 275
                                    && session.rendered_frames() > recovery_preview + 275,
                                "Recording failure stalled preview or publishing");
                        // Explicit new request after a failed recording, never auto-resume
                        // production.
                        interaction->request("RecordingStart");
                        require(recording->active(),
                                "Recording restart after storage recovery failed");
                        phase_time.restart();
                        stage = 2;
                    }
                }
                else if (stage == 9 && phase_time.elapsed() >= 30000)
                {
                    require(receiver.video >= previous_video + 1650,
                            "1080p60 network decode fell below 55 FPS");
                    require(session.rendered_frames() >= previous_preview + 1650,
                            "1080p60 preview fell below 55 FPS");
                    recordings.append(QJsonObject{
                        {"scope", "1080p60 preview and publish only"},
                        {"video_frames", static_cast<int>(receiver.video - previous_video)},
                        {"preview_frames",
                         static_cast<qint64>(session.rendered_frames() - previous_preview)},
                        {"window_ms", phase_time.elapsed()}});
                    require(session.stop_media_task(rkrobot::TaskKind::Publishing) == "Accepted",
                            "Unified publishing stop rejected");
                    stage = 5;
                }
                else if (stage == 5 && !publisher->active())
                {
                    require(owner.expired(), "Final audio source retained");
                    session.stop();
                    stage = 6;
                }
                else if (stage == 6 && session.phase() == "Idle")
                {
                    const auto result = session.report();
                    require(result.value("shared_video_subscribers").toInt() == 0
                                && result.value("shared_audio_subscribers").toInt() == 0,
                            "Final subscribers were retained");
                    require(result.value("camera_format_restored").toBool(),
                            "Camera format was not restored");
                    require(publisher->report().value("timestamp_errors").toInt() == 0,
                            "Publisher timestamp error");
                    require(!qEnvironmentVariableIsSet("RKROBOT_TEST_ENCODED_SLOW")
                                || slow_rejected,
                            "Encoded slow consumer was not isolated");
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
    timer.start(100);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const auto code = app.exec();
    if (slow)
    {
        gst_element_set_state(slow, GST_STATE_NULL);
        gst_object_unref(slow);
        slow = nullptr;
    }
    if (cue.state() != QProcess::NotRunning)
    {
        cue.terminate();
        if (!cue.waitForFinished(1000))
        {
            cue.kill();
            cue.waitForFinished(1000);
        }
    }
    session.shutdown();
    receiver.stop();
    const QJsonObject report{
        {"completed", completed},
        {"receiver_video_mode", cycle_detection ? "H265 access-unit validation; no local decode"
                                                : "decoded video"},
        {"preview_check", cycle_detection ? "liveness; not a 55 FPS throughput qualification"
                                          : "legacy throughput floor"},
        {"slow_consumer_rejected", slow_rejected},
        {"slow_consumer_release_ms", slow_release_ms},
        {"failure", failure},
        {"stage", stage},
        {"elapsed_ms", elapsed.elapsed()},
        {"cycles", finished},
        {"publish_restart_enabled", cycle_publish},
        {"publish_gap_checks", publish_gaps},
        {"detection_cycles", detection_cycles},
        {"physical_cue_sent", cue_sent},
        {"physical_cue_ok",
         cue_sent && cue.exitStatus() == QProcess::NormalExit && cue.exitCode() == 0},
        {"received_video", static_cast<int>(receiver.video.load())},
        {"received_audio", static_cast<int>(receiver.audio.load())},
        {"recordings", recordings},
        {"recovered_recording_failures", recovered_failures},
        {"resources", resources},
        {"baseline", baseline},
        {"final", session.report()}};
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return code == 0 && completed ? 0 : 1;
}
