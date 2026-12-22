#include "qt_video_session.hpp"
#include "shared_video_source.hpp"
#include "qt_publish_controller.hpp"
#include "qt_recording_controller.hpp"
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QGuiApplication>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTextStream>
#include <csignal>
#include <gst/gst.h>
#include <stdexcept>
#include <sys/stat.h>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

void save(const QString& path, const QJsonObject& object)
{
    QSaveFile file(path);
    const auto bytes = QJsonDocument(object).toJson();
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
            "Cannot save acceptance metadata");
}

struct Counters
{
    qint64 milliseconds{}, source{}, preview{}, recorded{}, published{};
};

double rate(qint64 first, qint64 last, qint64 milliseconds)
{
    require(milliseconds > 0 && first >= 0 && last >= first, "Counter/time identity changed");
    return (last - first) * 1000.0 / milliseconds;
}
} // namespace

int main(int argc, char** argv)
{
    std::signal(SIGTERM, interrupt);
    std::signal(SIGINT, interrupt);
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
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({"source", "camera, test or network", "source", "camera"});
    parser.addOption({"profile", "720p, 1080p or 1080p60", "profile", "1080p60"});
    parser.addOption({"input", "Explicit SRT network source", "url"});
    parser.addOption({"output", "Optional SRT publishing destination", "url"});
    parser.addOption({"folder", "Private acceptance output directory", "path"});
    parser.addOption({"hold", "Steady measurement seconds, 12..20", "seconds", "12"});
    parser.addOption({"frequency-guard", "Enable optional bounded frequency lease"});
    parser.process(app);
    const auto source = parser.value("source"), profile = parser.value("profile");
    const auto folder = parser.value("folder"), endpoint = parser.value("output");
    const bool network = source == "network", publishing = !endpoint.isEmpty();
    bool valid = false;
    const int hold = parser.value("hold").toInt(&valid);
    require(valid && hold >= 12 && hold <= 20 && QDir::isAbsolutePath(folder),
            "Invalid test bounds");
    require(source == "camera" || source == "test" || network, "Invalid source");
    require(profile == "720p" || profile == "1080p" || profile == "1080p60", "Invalid profile");
    require(!network || (!parser.value("input").isEmpty() && !publishing),
            "Network re-publishing is not qualified");
    require(QDir().mkpath(folder) && chmod(folder.toLocal8Bit().constData(), 0700) == 0,
            "Private output directory unavailable");
    gst_init(nullptr, nullptr);
    rkrobot::QtVideoSession session(source);
    session.configure_camera_profile(profile);
    if (network)
    {
        session.configure_network(parser.value("input"));
    }
    session.configure_recording(folder + "/recordings", false);
    session.configure_snapshot(folder + "/snapshots");
    session.configure_task_journal(folder + "/private/tasks.sqlite");
    if (parser.isSet("frequency-guard"))
    {
        session.enable_frequency_guard();
    }
    auto* recorder = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    require(recorder && publisher, "Media adapters unavailable");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML failed to load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface unavailable");
    session.attach(window, surface);

    const int target = source == "test" ? 30 : profile == "1080p60" ? 60 : 30;
    const int bitrate =
        source == "camera"
            ? int(rkrobot::camera_profile(profile.toStdString()).recording_bitrate_bps)
            : 2000000;
    QElapsedTimer elapsed, phase_time;
    elapsed.start();
    phase_time.start();
    QProcess probe;
    QJsonArray samples, resources;
    QJsonObject resource_summary, rates, concurrent, after_record, after_publish;
    Counters begin;
    unsigned phase = 0;
    qint64 next_sample = 0, publisher_mark = 0;
    qulonglong preview_mark = 0, previous_frames = 0;
    qint64 last_progress = 0;
    bool passed = false, probe_started = false;
    QString failure;
    auto task = [&](const char* kind)
    {
        return session.task_report().value("latest").toObject().value(kind).toObject();
    };
    auto counters = [&]
    {
        return Counters{elapsed.elapsed(),
                        session.report().value("shared_video_frames").toVariant().toLongLong(),
                        qint64(session.rendered_frames()),
                        recorder->report().value("encoded_video_buffers").toVariant().toLongLong(),
                        qint64(publisher->video_buffers())};
    };
    auto start_record = [&]
    {
        require(session.submit_media_task(rkrobot::TaskKind::Recording, {}, "budget-record")
                    == "Accepted",
                "Unified task owner rejected recording");
    };
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                const auto now = elapsed.elapsed();
                require(!interrupted && now < (hold + 40) * 1000,
                        "Acceptance interrupted or timed out");
                if (session.rendered_frames() > previous_frames)
                {
                    previous_frames = session.rendered_frames();
                    last_progress = now;
                }
                require(now - last_progress < 10000 && session.phase() != "Error",
                        "Preview stalled or failed");
                require(recorder->phase() != "Error" && publisher->phase() != "Error",
                        "Media backend failed");
                if (now >= next_sample)
                {
                    samples.append(QJsonObject{
                        {"elapsed_ms", now}, {"phase", int(phase)}, {"session", session.report()}});
                    save(folder + "/progress.json", {{"phase", int(phase)}, {"elapsed_ms", now}});
                    next_sample = now + 1000;
                }
                if (phase == 0 && session.phase() == "Playing" && session.rendered_frames() > 60
                    && now > 3000
                    && session.task_report()
                           .value("resources")
                           .toObject()
                           .value("admit_new")
                           .toBool())
                {
                    if (network)
                    {
                        session.toggleNetworkAudio();
                        require(session.audio()->property("active").toBool(),
                                "Network speaker did not start");
                    }
                    if (publishing)
                    {
                        require(session.submit_media_task(rkrobot::TaskKind::Publishing,
                                                          {{"endpoint", endpoint},
                                                           {"bitrate", bitrate},
                                                           {"gop", 30},
                                                           {"microphone", false}},
                                                          "budget-publish")
                                    == "Accepted",
                                "Unified task owner rejected publishing");
                        phase = 1;
                    }
                    else
                    {
                        start_record();
                        phase = 2;
                    }
                    phase_time.restart();
                }
                else if (phase == 1 && task("publishing").value("state") == "Running")
                {
                    start_record();
                    phase = 2;
                    phase_time.restart();
                }
                else if (phase == 2 && task("recording").value("state") == "Running"
                         && phase_time.elapsed() > 2500)
                {
                    if (source == "camera" && profile == "1080p60" && publishing)
                    {
                        require(recorder->shared_video_encoder()
                                    && recorder->shared_video_encoder()
                                           == publisher->shared_video_encoder(),
                                "1080p60 did not reuse its hardware encoder");
                    }
                    probe.start(QCoreApplication::applicationDirPath() + "/resource_probe",
                                {"--pid",
                                 QString::number(QCoreApplication::applicationPid()),
                                 "--duration-seconds",
                                 QString::number(hold),
                                 "--warmup-seconds",
                                 "0"});
                    probe_started = true;
                    begin = counters();
                    concurrent = session.report();
                    phase = 3;
                }
                else if (phase == 3 && probe.state() == QProcess::NotRunning)
                {
                    require(probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0,
                            "Resource observation failed");
                    for (const auto& line : probe.readAllStandardOutput().split('\n'))
                    {
                        if (line.isEmpty())
                        {
                            continue;
                        }
                        const auto item = QJsonDocument::fromJson(line).object();
                        require(!item.isEmpty(), "Invalid resource observation JSON");
                        if (item.value("type") == "summary")
                        {
                            resource_summary = item;
                        }
                        else if (item.value("type") == "sample")
                        {
                            resources.append(item);
                        }
                    }
                    require(resource_summary.value("valid").toBool()
                                && resource_summary.value("completed").toBool(),
                            "Incomplete resource observation");
                    const auto end = counters();
                    const auto duration = end.milliseconds - begin.milliseconds;
                    rates = {{"duration_ms", duration},
                             {"target_fps", target},
                             {"source_fps", rate(begin.source, end.source, duration)},
                             {"preview_fps", rate(begin.preview, end.preview, duration)},
                             {"record_fps", rate(begin.recorded, end.recorded, duration)}};
                    if (publishing)
                    {
                        rates.insert("publish_fps", rate(begin.published, end.published, duration));
                    }
                    require(rates.value("source_fps").toDouble() >= target * .9
                                && rates.value("record_fps").toDouble() >= target * .9
                                && rates.value("preview_fps").toDouble() >= 24,
                            "Steady capture/record/preview budget missed");
                    require(!publishing || rates.value("publish_fps").toDouble() >= target * .9,
                            "Steady publishing budget missed");
                    require(recorder->report().value("timestamp_errors").toInt() == 0,
                            "Recording timestamps regressed");
                    require(!network || recorder->report().value("audio_source") == "network_pcm",
                            "Network recording used a local audio device");
                    require(
                        !network
                            || (session.audio()->property("active").toBool()
                                && session.report().value("shared_audio_subscribers").toInt() == 2),
                        "Network PCM was not shared with playback");
                    require(session.report().value("source_instances")
                                == concurrent.value("source_instances"),
                            "Steady test reopened its source");
                    concurrent = session.report();
                    publisher_mark = publisher->video_buffers();
                    require(session.stop_media_task(rkrobot::TaskKind::Recording) == "Accepted",
                            "Canonical recording stop rejected");
                    phase = 4;
                    phase_time.restart();
                }
                else if (phase == 4 && task("recording").value("state") == "Completed"
                         && phase_time.elapsed() > 2000)
                {
                    require(!publishing
                                || qint64(publisher->video_buffers()) > publisher_mark + target,
                            "Stopping recording stopped publishing");
                    after_record = session.report();
                    if (publishing)
                    {
                        require(session.stop_media_task(rkrobot::TaskKind::Publishing)
                                    == "Accepted",
                                "Canonical publish stop rejected");
                    }
                    if (network)
                    {
                        session.toggleNetworkAudio();
                    }
                    phase = 5;
                    phase_time.restart();
                    preview_mark = session.rendered_frames();
                }
                else if (phase == 5 && !publisher->active() && phase_time.elapsed() > 3500)
                {
                    require(!publishing || task("publishing").value("state") == "Cancelled",
                            "Publisher did not finish its canonical task");
                    require(session.rendered_frames() > preview_mark + 30
                                && session.report().value("source_instances")
                                       == concurrent.value("source_instances"),
                            "Task stop destroyed or reopened preview source");
                    require(!publishing
                                || (publisher->report().value("stop_drained").toBool()
                                    && publisher->report().value("tail_settled").toBool()),
                            "Healthy user stop did not confirm local drain and transport grace");
                    after_publish = session.report();
                    passed = true;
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
    const int code = app.exec();
    if (probe_started && probe.state() != QProcess::NotRunning)
    {
        probe.kill();
        probe.waitForFinished(2000);
    }
    session.shutdown();
    const auto final = session.report();
    passed = passed && code == 0 && final.value("errors").toInt() == 0
             && final.value("shared_video_subscribers").toInt() == 0
             && final.value("camera_format_restored").toBool();
    save(folder + "/report.json",
         {{"passed", passed},
          {"failure", failure},
          {"source", source},
          {"profile", profile},
          {"phase", int(phase)},
          {"rates", rates},
          {"samples", samples},
          {"resource_samples", resources},
          {"resource_summary", resource_summary},
          {"concurrent", concurrent},
          {"after_record", after_record},
          {"after_publish", after_publish},
          {"final", final}});
    QTextStream(stdout) << (passed ? "PASS" : "FAIL") << ": " << failure << '\n';
    return passed ? 0 : 1;
}
