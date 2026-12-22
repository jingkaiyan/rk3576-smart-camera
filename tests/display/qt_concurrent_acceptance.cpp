#include "qt_video_session.hpp"
#include "qt_publish_controller.hpp"
#include "qt_recording_controller.hpp"
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QProcess>
#include <QFileInfo>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <csignal>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

bool save(const QString& path, const QJsonObject& value)
{
    QSaveFile file(path);
    const auto bytes = QJsonDocument(value).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}
int run_detection_preview(QGuiApplication& app, rkrobot::QtVideoSession& session,
                          QObject* button, const QString& path, int seconds, bool adaptive)
{
    const unsigned rates[] = {12, 18, 24, 30, 45, 60};
    unsigned index = 0;
    QElapsedTimer run, slot;
    QTimer timer;
    QJsonObject begin;
    QJsonArray samples;
    const unsigned count = adaptive ? 1 : sizeof(rates) / sizeof(rates[0]);
    run.start();
    timer.setInterval(100);
    QObject::connect(&timer, &QTimer::timeout, &app, [&]
    {
        if (interrupted || run.elapsed() >= seconds * 1000 || session.phase() == "Error")
        {
            app.quit();
            return;
        }
        if (!slot.isValid())
        {
            if (session.phase() != "Playing" || session.rendered_frames() < 180)
                return;
            if (!button->property("enabled").toBool()
                || !QMetaObject::invokeMethod(button, "clicked") || !session.detecting())
            {
                app.quit();
                return;
            }
            if (!adaptive)
                session.set_fixed_detection_rate(rates[index]);
            slot.start();
        }
        if (begin.isEmpty() && slot.elapsed() >= (adaptive ? 26000 : 3000))
        {
            begin = session.report();
            slot.restart();
        }
        else if (!begin.isEmpty() && slot.elapsed() >= (adaptive ? 85000 : 16000))
        {
            const auto end = session.report();
            const auto delta = [&](const char* section, const char* field)
            {
                return end.value(section).toObject().value(field).toDouble()
                       - begin.value(section).toObject().value(field).toDouble();
            };
            const auto elapsed_ms = slot.elapsed();
            const auto fps = [&](const char* section, const char* field)
            { return delta(section, field) * 1000.0 / elapsed_ms; };
            const auto detection = end.value("detection").toObject();
            samples.append(QJsonObject{
                {"request_fps", adaptive ? detection.value("rate_limit").toInt() : int(rates[index])}, {"window_ms", elapsed_ms},
                {"capture_fps", fps("camera_pool", "capture_frames")},
                {"capture_gaps", delta("camera_pool", "sequence_gaps")},
                {"display_fps", fps("drm_preview", "presented_frames")},
                {"inference_fps", fps("detection", "frames")},
                {"latest_frame_age_ms", detection.value("frame_age_ms")},
                {"error", detection.value("error")}});
            if (++index == count)
            {
                app.quit();
                return;
            }
            session.set_fixed_detection_rate(rates[index]);
            begin = {};
            slot.restart();
        }
    });
    timer.start();
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    app.exec();
    session.shutdown();
    const auto measured = samples.isEmpty() ? QJsonObject{} : samples.first().toObject();
    const bool complete = index == count;
    const bool passed = complete && (!adaptive || (measured.value("capture_gaps").toInt(-1) == 0
                                && measured.value("capture_fps").toDouble() >= 59
                                && measured.value("inference_fps").toDouble() >= 59
                                && measured.value("display_fps").toDouble() >= 55));
    return save(path, {{"samples", samples}, {"complete", complete}, {"passed", passed}})
                   && passed ? 0 : 1;
}

int run_recording_and_detection(QGuiApplication& app,
                                rkrobot::QtVideoSession& session,
                                const QString& endpoint,
                                const QString& path,
                                int seconds,
                                unsigned detection_fps,
                                bool adaptive,
                                bool concurrent,
                                bool require_person_motion,
                                QObject* detection_button)
{
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    if (!publisher || !recording || !recording->set_recording_policy(true, 60, false, 20, 7))
        return 2;

    const unsigned publish_bitrate = session.camera_profile_name() == "1080p60"
                                         ? 12000000U : 20000000U;
    enum class Stage { Preview, Detection, Publish, Warmup, Measure, Stop, Complete };
    Stage stage = Stage::Preview;
    QElapsedTimer run, interval;
    QJsonObject begin, end;
    bool detection_resumed = false;
    qint64 last_detection_ms = 0, max_detection_gap_ms = 0;
    qint64 last_detection_frames = 0;
    bool detection_starved = false;
    double max_detection_age_ms = 0;
    int person_peak = 0, motion_peak = 0;
    unsigned usable_samples = 0;
    QTimer timer;
    run.start();
    timer.setInterval(100);
    QObject::connect(&timer, &QTimer::timeout, &app, [&]
    {
        if (interrupted || run.elapsed() >= seconds * 1000 || session.phase() == "Error"
            || publisher->phase() == "Failed" || recording->phase() == "Failed")
        {
            app.quit();
            return;
        }
        switch (stage)
        {
        case Stage::Preview:
            if (session.phase() == "Playing" && session.rendered_frames() >= 60)
            {
                if (detection_fps || adaptive || concurrent)
                {
                    if (!detection_button->property("enabled").toBool()
                        || !QMetaObject::invokeMethod(detection_button, "clicked")
                        || !session.detecting())
                    {
                        app.quit();
                        return;
                    }
                    if (!adaptive && !concurrent)
                        session.set_fixed_detection_rate(detection_fps);
                    stage = Stage::Detection;
                    break;
                }
                session.startPublishing(endpoint, publish_bitrate, 60, false);
                stage = Stage::Publish;
            }
            break;
        case Stage::Detection:
            if (session.report().value("detection").toObject().value("frames").toInt() >= 4)
            {
                session.startPublishing(endpoint, publish_bitrate, 60, false);
                stage = Stage::Publish;
            }
            break;
        case Stage::Publish:
            if (publisher->phase() == "Publishing" && publisher->video_buffers() >= 60)
            {
                session.startRecording();
                stage = Stage::Warmup;
                interval.start();
            }
            break;
        case Stage::Warmup:
            if (recording->phase() == "Recording" && interval.elapsed() >= 3000)
            {
                begin = session.report();
                last_detection_frames = begin.value("detection").toObject().value("frames").toInt();
                last_detection_ms = run.elapsed();
                if (!save(path + ".ready", {{"stage", "measuring"}}))
                {
                    app.quit();
                    break;
                }
                interval.restart();
                stage = Stage::Measure;
            }
            break;
        case Stage::Measure:
            if (concurrent)
            {
                const auto detection = session.report().value("detection").toObject();
                const auto frames = detection.value("frames").toInt();
                person_peak = std::max(person_peak, detection.value("person_count").toInt());
                motion_peak = std::max(motion_peak, detection.value("motion_regions").toInt());
                usable_samples += detection.value("usable").toBool();
                max_detection_age_ms = std::max(max_detection_age_ms,
                                               detection.value("frame_age_ms").toDouble());
                const auto gap = run.elapsed() - last_detection_ms;
                max_detection_gap_ms = std::max(max_detection_gap_ms, gap);
                if (frames > last_detection_frames)
                {
                    last_detection_frames = frames;
                    last_detection_ms = run.elapsed();
                }
                if (gap > 500)
                {
                    detection_starved = true;
                    app.quit();
                    break;
                }
            }
            if (recording->phase() != "Recording" || publisher->phase() != "Publishing"
                || ((detection_fps || adaptive) && !session.detecting()))
            {
                app.quit();
                break;
            }
            if (interval.elapsed() >= (seconds - 20) * 1000)
            {
                end = session.report();
                end.insert("window_ms", interval.elapsed());
                recording->stop();
                publisher->stop();
                stage = Stage::Stop;
            }
            break;
        case Stage::Stop:
            if (recording->phase() == "Completed" && publisher->phase() == "Stopped")
            {
                if (adaptive || concurrent)
                {
                    const auto detection = session.report().value("detection").toObject();
                    const auto frames = end.value("detection").toObject().value("frames").toInt();
                    detection_resumed = detection.value("rate_limit").toInt() > 0
                                        && detection.value("frames").toInt() >= frames + 4;
                    if (!detection_resumed
                        || (concurrent && detection.value("rate_limit").toInt() < 45))
                        break;
                }
                stage = Stage::Complete;
                app.quit();
            }
            break;
        case Stage::Complete:
            break;
        }
    });
    timer.start();
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    app.exec();
    const auto stopped = session.report();
    session.shutdown();
    const auto final = session.report();
    const auto window_ms = end.value("window_ms").toDouble();
    const auto delta = [&](const char* group, const char* counter)
    {
        return end.value(group).toObject().value(counter).toDouble()
               - begin.value(group).toObject().value(counter).toDouble();
    };
    const auto fps = [&](const char* group, const char* counter)
    {
        return window_ms > 0 ? 1000 * delta(group, counter) / window_ms : 0;
    };
    const auto capture_fps = fps("camera_pool", "capture_frames");
    const auto encoder_fps = fps("shared_encoder", "output_frames");
    const auto recorded_fps = fps("recording", "encoded_video_buffers");
    const auto published_fps = fps("publisher", "video_buffers");
    const auto display_fps = fps("drm_preview", "presented_frames");
    const auto inference_fps = fps("detection", "frames");
    const auto capture_gaps = delta("camera_pool", "sequence_gaps");
    const bool lifecycle_passed = stage == Stage::Complete && final.value("passed").toBool()
                                  && final.value("camera_format_restored").toBool();
    const auto rate_at_end = end.value("detection").toObject().value("rate_limit").toInt(-1);
    const bool detection_passed = concurrent ? rate_at_end > 0 && inference_fps >= 29
                                                    && !detection_starved && max_detection_age_ms <= 500
                                                    && detection_resumed
                                          : adaptive ? rate_at_end == 0 && inference_fps == 0
                                                   && detection_resumed
                                          : inference_fps >= detection_fps * .98;
    const bool passed = lifecycle_passed && capture_gaps == 0 && capture_fps >= 59
                        && encoder_fps >= 59 && recorded_fps >= 59 && published_fps >= 59
                        && display_fps >= ((adaptive || concurrent) ? 55 : 59)
                        && detection_passed
                        && (!require_person_motion || (person_peak > 0 && motion_peak > 0 && usable_samples > 0));
    const QJsonObject measured{{"capture_fps", capture_fps}, {"encoder_fps", encoder_fps},
                               {"recorded_fps", recorded_fps}, {"published_fps", published_fps},
                               {"display_fps", display_fps}, {"inference_fps", inference_fps},
                               {"capture_gaps", capture_gaps}};
    return save(path, {{"passed", passed}, {"lifecycle_passed", lifecycle_passed},
                       {"stage", static_cast<int>(stage)}, {"adaptive_detection", adaptive},
                       {"concurrent_detection", concurrent},
                       {"person_motion_required", require_person_motion},
                       {"person_peak", person_peak}, {"motion_peak", motion_peak},
                       {"usable_samples", static_cast<int>(usable_samples)},
                       {"max_detection_progress_gap_ms", max_detection_gap_ms},
                       {"detection_starved", detection_starved},
                       {"max_detection_frame_age_ms", max_detection_age_ms},
                       {"detection_resumed", detection_resumed}, {"measured", measured},
                       {"begin", begin}, {"end", end}, {"stopped", stopped}, {"final", final}})
                   && passed ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    if (std::signal(SIGTERM, interrupt) == SIG_ERR || std::signal(SIGINT, interrupt) == SIG_ERR)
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
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({"render-effects", "Use the texture camera branch for comparison"});
    parser.addOption({"source", "camera or synthetic test", "source", "camera"});
    parser.addOption({"camera-profile", "Fixed camera mode", "profile", "1080p60"});
    parser.addOption({"auto-start", "Compatibility with the DRM session launcher"});
    parser.addOption({"config", "Ignored: acceptance never loads saved preferences", "path"});
    parser.addOption({"endpoint", "Explicit SRT test destination", "url"});
    parser.addOption({"report", "Absolute metadata report path", "path"});
    parser.addOption({"seconds", "Bounded test duration, 45..300", "seconds", "180"});
    parser.addOption({"record-dir", "Record with detection during the publishing acceptance test", "directory"});
    parser.addOption({"detection-fps", "Detection frame-rate cap, 0 disables detection", "fps", "60"});
    parser.addOption({"detection-preview-sweep", "Measure detection and capture rate without encoding"});
    parser.addOption({"concurrent-detection", "Verify continuous perception in 1080p60 work mode"});
    parser.addOption({"person-motion", "Require a real person and moving image region in the combined test"});
    parser.addOption({"adaptive-detection", "Use the 4K60 media-priority detection policy"});
    parser.addOption({"detection-model", "Absolute RKNN model for the combined camera test", "path"});
    parser.process(app);
    bool valid = false;
    const int seconds = parser.value("seconds").toInt(&valid);
    const auto source = parser.value("source"), path = parser.value("report");
    if (!valid || seconds < 45 || seconds > 300 || (!parser.isSet("detection-preview-sweep") && parser.value("endpoint").isEmpty())
        || !path.startsWith('/') || (source != "camera" && source != "test"))
    {
        return 2;
    }
    if (parser.isSet("concurrent-detection")
        && (parser.value("camera-profile") != "1080p60"
            || parser.isSet("adaptive-detection") || !parser.isSet("detection-model")))
        return 2;
    if (parser.isSet("person-motion") && !parser.isSet("concurrent-detection"))
        return 2;
    gst_init(nullptr, nullptr);
    int result = 1;
    {
        rkrobot::QtVideoSession session(source);
        session.configure_camera_profile(parser.value("camera-profile"));
        const bool combined = parser.isSet("detection-model");
        if (combined && (source != "camera" || (!parser.isSet("detection-preview-sweep")
                                               && !parser.value("record-dir").startsWith('/'))
                         || !parser.value("detection-model").startsWith('/')))
            return 2;
        session.configure_recording(combined ? parser.value("record-dir") : QString{}, false);
        if (combined)
            session.configure_detection(parser.value("detection-model"), "split", "auto");
        if (parser.isSet("render-effects") && !session.selectRendering(true))
        {
            return 2;
        }
        QString dependencies;
        if (!session.check_dependencies(dependencies))
        {
            QTextStream(stderr) << dependencies << '\n';
            return 1;
        }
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
        if (combined)
        {
            bool rate_valid = false;
            const auto rate = parser.value("detection-fps").toUInt(&rate_valid);
            auto* detection_button = window->findChild<QObject*>("npuDetectionButton");
            if (!rate_valid || rate > 60 || !detection_button)
                return 2;
            if (parser.isSet("detection-preview-sweep"))
                return run_detection_preview(app, session, detection_button, path, seconds,
                                             parser.isSet("adaptive-detection"));
            return run_recording_and_detection(app, session, parser.value("endpoint"), path,
                                               seconds, rate,
                                               parser.isSet("adaptive-detection"),
                                               parser.isSet("concurrent-detection"),
                                               parser.isSet("person-motion"), detection_button);
        }
        auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
        if (!publisher)
        {
            return 1;
        }
        enum class Phase
        {
            Warmup,
            PublishFirst,
            StopFirst,
            PreviewOnly,
            PublishSecond,
            StopSecond,
            Complete
        };
        Phase phase = Phase::Warmup;
        QElapsedTimer clock, stage;
        clock.start();
        stage.start();
        QProcess resources;
        const auto probe = QCoreApplication::applicationDirPath() + "/resource_probe";
        if (!QFileInfo(probe).isExecutable())
        {
            return 2;
        }
        resources.start(probe,
                        {"--pid",
                         QString::number(QCoreApplication::applicationPid()),
                         "--duration-seconds",
                         QString::number(seconds - 30),
                         "--warmup-seconds",
                         QString::number(qMin(10, (seconds - 30) / 3))});
        if (!resources.waitForStarted(3000))
        {
            return 2;
        }
        QString failure;
        QJsonArray samples;
        QJsonObject checkpoints;
        qulonglong previous_frames = 0;
        qint64 last_progress = 0;
        int next_sample = 0;
        const int hold_ms = (seconds * 1000 - 30000) / 2;
        QTimer timer;
        QObject::connect(
            &timer,
            &QTimer::timeout,
            &app,
            [&]
            {
                const auto now = clock.elapsed();
                const auto frames = session.rendered_frames();
                if (frames > previous_frames)
                {
                    previous_frames = frames;
                    last_progress = now;
                }
                if (interrupted || now > seconds * 1000 || session.phase() == "Error"
                    || publisher->phase() == "Error" || now - last_progress > 10000)
                {
                    failure =
                        interrupted ? "Interrupted" : "Timeout, stalled preview or backend error";
                    app.quit();
                    return;
                }
                if (now >= next_sample)
                {
                    samples.append(QJsonObject{{"elapsed_ms", now},
                                               {"stage", static_cast<int>(phase)},
                                               {"session", session.report()}});
                    next_sample += 1000;
                }
                auto start = [&]
                {
                    session.startPublishing(parser.value("endpoint"), 6000000, 60, false);
                    stage.restart();
                };
                switch (phase)
                {
                case Phase::Warmup:
                    if (session.phase() == "Playing" && frames > 60 && stage.elapsed() > 3000)
                    {
                        checkpoints.insert("preview", session.report());
                        start();
                        phase = Phase::PublishFirst;
                    }
                    break;
                case Phase::PublishFirst:
                case Phase::PublishSecond:
                    if (stage.elapsed() > 10000 && publisher->phase() != "Publishing")
                    {
                        failure = "Publisher did not remain Publishing";
                        app.quit();
                        break;
                    }
                    if (stage.elapsed() >= hold_ms && publisher->video_buffers() > 300
                        && publisher->audio_buffers() > 30)
                    {
                        const bool first = phase == Phase::PublishFirst;
                        checkpoints.insert(first ? "first_publish" : "second_publish",
                                           session.report());
                        publisher->stop();
                        stage.restart();
                        phase = first ? Phase::StopFirst : Phase::StopSecond;
                    }
                    break;
                case Phase::StopFirst:
                case Phase::StopSecond:
                    if (!publisher->active())
                    {
                        if (publisher->phase() != "Stopped")
                        {
                            failure = "Publisher did not stop cleanly";
                            app.quit();
                            break;
                        }
                        if (phase == Phase::StopSecond)
                        {
                            phase = Phase::Complete;
                            app.quit();
                        }
                        else
                        {
                            checkpoints.insert("first_stopped", session.report());
                            stage.restart();
                            phase = Phase::PreviewOnly;
                        }
                    }
                    else if (stage.elapsed() > 10000)
                    {
                        failure = "Publisher stop timeout";
                        app.quit();
                    }
                    break;
                case Phase::PreviewOnly:
                    if (stage.elapsed() > 5000)
                    {
                        checkpoints.insert("preview_after_stop", session.report());
                        start();
                        phase = Phase::PublishSecond;
                    }
                    break;
                case Phase::Complete:
                    break;
                }
            });
        timer.start(200);
        QTimer::singleShot(750, &session, &rkrobot::QtVideoSession::start);
        app.exec();
        // Finish observation while this PID is alive; a normal UI exit must not
        // be confused with an unexpected monitored-process failure.
        const bool resource_finished =
            resources.state() == QProcess::NotRunning || resources.waitForFinished(3000);
        if (!resource_finished)
        {
            resources.kill();
            resources.waitForFinished(3000);
        }
        QJsonArray resource_samples;
        QJsonObject resource_summary;
        for (const auto& line : resources.readAllStandardOutput().split('\n'))
        {
            if (line.isEmpty())
            {
                continue;
            }
            const auto document = QJsonDocument::fromJson(line);
            if (!document.isObject())
            {
                failure = "Malformed resource observation";
                break;
            }
            const auto item = document.object();
            if (item.value("type") == "summary")
            {
                resource_summary = item;
            }
            else
            {
                resource_samples.append(item);
            }
        }
        session.shutdown();
        const auto final = session.report();
        const auto drm = final.value("drm_preview").toObject();
        const bool dma_valid = final.value("preview_backend") != "drm"
                               || (drm.value("dma_frames").toDouble() > 0
                                   && drm.value("cpu_map_attempts").toDouble() == 0
                                   && drm.value("rejected_buffers").toDouble() == 0);
        const bool released = final.value("source_instances").toInt() == 1
                              && final.value("shared_video_subscribers").toInt(-1) == 0
                              && final.value("shared_video_delivery_errors").toDouble() == 0
                              && !publisher->active() && publisher->phase() == "Stopped";
        const auto stopped = checkpoints.value("first_stopped").toObject();
        const auto resumed = checkpoints.value("preview_after_stop").toObject();
        const bool continued = resumed.value("rendered_frames").toDouble()
                                   > stopped.value("rendered_frames").toDouble()
                               && stopped.value("shared_video_subscribers").toInt() == 1
                               && resumed.value("source_instances").toInt() == 1;
        const bool resource_valid =
            resource_finished && resources.exitStatus() == QProcess::NormalExit
            && resources.exitCode() == 0 && resource_summary.value("valid").toBool()
            && resource_summary.value("completed").toBool();
        const auto remote = final.value("drm_remote").toObject();
        const bool remote_valid =
            !remote.value("requested").toBool()
            || (remote.value("errors").toInt() == 0 && remote.value("frames").toDouble() > 0);
        const bool passed = phase == Phase::Complete && failure.isEmpty()
                            && final.value("passed").toBool()
                            && final.value("camera_format_restored").toBool() && dma_valid
                            && released && continued && resource_valid;
        QJsonObject report{{"passed", passed},
                           {"failure", failure},
                           {"elapsed_ms", clock.elapsed()},
                           {"checkpoints", checkpoints},
                           {"samples", samples},
                           {"final", final},
                           {"resource_samples", resource_samples},
                           {"resource_summary", resource_summary},
                           {"resource_observation_valid", resource_valid},
                           {"remote_display_contract_valid", remote_valid},
                           {"shared_source_release_valid", released},
                           {"preview_continued_after_publish_stop", continued},
                           {"dma_contract_valid", dma_valid},
                           {"scope",
                            "Camera preview and shared publishing lifecycle; silent audio, no "
                            "recordings or snapshots"}};
        result = save(path, report) && passed ? 0 : 1;
        QTextStream(stdout) << "Concurrent acceptance: " << (passed ? "passed" : "failed") << '\n';
    }
    gst_deinit();
    return result;
}
