#include "qt_recording_controller.hpp"
#include "gst_mpp_backend.hpp"
#include "qt_video_session.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTextStream>
#include <gst/gst.h>
#include <stdexcept>

namespace
{
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        throw std::runtime_error(detail);
    }
}

class Sender
{
  public:
    ~Sender()
    {
        stop();
    }

    void start()
    {
        stop();
        GError* error = nullptr;
        pipeline_ =
            gst_parse_launch("videotestsrc is-live=true pattern=ball ! "
                             "video/x-raw,format=NV12,width=1280,height=720,framerate=30/1 ! "
                             "mpph265enc bps=4000000 gop=30 max-pending=4 ! h265parse "
                             "config-interval=-1 ! "
                             "video/x-h265,stream-format=byte-stream,alignment=au ! "
                             "queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 ! mux. "
                             "audiotestsrc is-live=true wave=silence ! "
                             "audio/x-raw,format=S16LE,rate=48000,channels=1 ! "
                             "voaacenc ! aacparse ! queue max-size-buffers=4 max-size-bytes=0 "
                             "max-size-time=0 ! "
                             "mux. "
                             "mpegtsmux name=mux alignment=7 ! "
                             "srtsink uri=srt://127.0.0.1:19837?mode=listener "
                             "wait-for-connection=false "
                             "sync=false poll-timeout=100 latency=80",
                             &error);
        const bool valid = !error && pipeline_;
        g_clear_error(&error);
        require(valid, "synthetic sender graph unavailable");
        require(gst_element_set_state(pipeline_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "synthetic sender failed to play");
    }

    void stop()
    {
        if (pipeline_)
        {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
            pipeline_ = nullptr;
        }
    }

  private:
    GstElement* pipeline_{};
};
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
    rkrobot::ensure_mpp_color_backend();
    {
        rkrobot::QtVideoSession policy("network");
        bool rejected = false;
        try
        {
            policy.configure_network("rtmp://127.0.0.1/live/contract",
                                     rkrobot::SrtTiming::PreservePts);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "RTMP must not select the SRT PTS strategy");
    }

    bool external_sender = false;
    bool timestamp_fault = false;
    bool preserve_pts = false;
    bool retain_recordings = false;
    bool finish_after_recovery = false;
    int stability_ms = 0;
    QString source_uri = "srt://127.0.0.1:19837?mode=caller&latency=80";
    QString checkpoint_path;
    for (int index = 1; index < argc; ++index)
    {
        const QString argument = QString::fromLocal8Bit(argv[index]);
        if (argument == "--external-sender")
        {
            external_sender = true;
        }
        else if (argument == "--finish-after-recovery")
        {
            finish_after_recovery = true;
        }
        else if (argument == "--timestamp-fault")
        {
            timestamp_fault = true;
        }
        else if (argument == "--preserve-pts")
        {
            preserve_pts = true;
        }
        else if (argument == "--retain-recordings")
        {
            retain_recordings = true;
        }
        else if (argument == "--source-uri" && index + 1 < argc)
        {
            source_uri = QString::fromLocal8Bit(argv[++index]);
        }
        else if (argument == "--checkpoint" && index + 1 < argc)
        {
            checkpoint_path = QString::fromLocal8Bit(argv[++index]);
        }
        else if (argument == "--stability-ms" && index + 1 < argc)
        {
            bool valid = false;
            stability_ms = QString::fromLocal8Bit(argv[++index]).toInt(&valid);
            require(valid && stability_ms >= 1000 && stability_ms <= 600000,
                    "stability duration must be between 1000 and 600000 milliseconds");
        }
    }
    require(!external_sender || !checkpoint_path.isEmpty(),
            "external sender mode requires a checkpoint path");
    const auto output_root = qEnvironmentVariable(
        "RKROBOT_RECOVERY_OUTPUT_ROOT", QDir::currentPath() + "/build/pull-recovery");
    QTemporaryDir recordings(output_root + "/synthetic-record-XXXXXX");
    require(recordings.isValid(), "private synthetic recording directory unavailable");
    recordings.setAutoRemove(!retain_recordings);
    Sender sender;
    rkrobot::QtVideoSession session("network");
    require(!timestamp_fault || (external_sender && !finish_after_recovery && stability_ms == 0),
            "timestamp fault mode requires the external recovery/cancel sequence");
    if (timestamp_fault || preserve_pts)
    {
        session.configure_network(source_uri, rkrobot::SrtTiming::PreservePts);
    }
    else
    {
        session.configure_network(source_uri);
    }
    session.configure_recording(recordings.path(), false);
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    require(recording, "recording consumer unavailable");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML load failed");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window->findChild<QQuickItem*>("videoSurface");
    auto* mask = window->findChild<QQuickItem*>("networkUnavailableMask");
    require(surface && mask, "video/mask surface missing");
    session.attach(window, surface);
    int stage = 0;
    bool completed = false;
    QString failure;
    QJsonObject checkpoints;
    int published_stage = -1;
    QString published_phase;
    QElapsedTimer stability;
    qulonglong stability_start_frames = 0;
    int recovered_source_instances = 0;
    const auto publish_status = [&]
    {
        if (!external_sender || (published_stage == stage && published_phase == session.phase()))
        {
            return;
        }
        QSaveFile file(checkpoint_path);
        require(file.open(QIODevice::WriteOnly), "cannot open external checkpoint");
        const QJsonObject status{
            {"stage", stage},
            {"phase", session.phase()},
            {"received_frames", static_cast<qint64>(session.received_frames())},
            {"checkpoints", checkpoints}};
        require(file.write(QJsonDocument(status).toJson(QJsonDocument::Compact)) > 0,
                "cannot write external checkpoint");
        require(file.commit(), "cannot commit external checkpoint");
        published_stage = stage;
        published_phase = session.phase();
    };
    QElapsedTimer deadline, stopped;
    deadline.start();
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                require(deadline.elapsed() < (stability_ms > 0 ? stability_ms + 15000 : 24000),
                        "pull recovery test timeout");
                require(session.phase() != "Error", "network recovery ended in error");
                publish_status();
                if (stability_ms > 0)
                {
                    if (stage == 0 && session.phase() == "Playing"
                        && session.received_frames() > 10)
                    {
                        checkpoints.insert("stability_start", session.report());
                        stability_start_frames = session.received_frames();
                        stability.start();
                        stage = 100;
                    }
                    else if (stage == 100)
                    {
                        require(session.phase() == "Playing",
                                "session left Playing during impaired-link stability window");
                        const auto report = session.report();
                        require(report.value("source_instances").toInt() == 1
                                    && report.value("network").toObject().value("retries").toInt()
                                           == 0,
                                "impaired link caused an unexpected source recovery");
                        if (stability.elapsed() >= stability_ms)
                        {
                            const auto received = session.received_frames();
                            const auto minimum_frames =
                                static_cast<qulonglong>(stability_ms) * 15 / 1000;
                            require(received >= stability_start_frames + minimum_frames,
                                    "decoded frame progress fell below the stability floor");
                            if (stability_ms >= 15000)
                            {
                                const auto timeline =
                                    report.value("network").toObject().value("timeline").toObject();
                                for (const auto* track : {"video", "audio"})
                                {
                                    const auto stats = timeline.value(track).toObject();
                                    require(stats.value("samples").toInt() >= 16
                                                && stats.value("regressions").toInt() == 0
                                                && stats.value("invalid_pts").toInt() == 0
                                                && stats.value("rate_error_ppm").isDouble(),
                                            "continuous A/V timeline was not measurable");
                                }
                            }
                            checkpoints.insert("stability_end", report);
                            stage = 110;
                            completed = true;
                            app.quit();
                        }
                    }
                    return;
                }
                if (stage == 0 && session.phase() == "Playing" && session.received_frames() > 10)
                {
                    checkpoints.insert("initial", session.report());
                    session.toggleNetworkAudio();
                    require(session.audio()->property("active").toBool(),
                            "Network audio did not start");
                    session.startRecording();
                    stage = 10;
                }
                else if (stage == 10 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 5)
                {
                    checkpoints.insert("recording", session.report());
                    if (external_sender)
                    {
                        stage = 11;
                    }
                    else
                    {
                        sender.stop();
                        stage = 1;
                    }
                }
                else if ((stage == 1 || stage == 11) && session.phase() == "Recovering")
                {
                    require(mask->isVisible(), "old network picture was not masked");
                    const auto report = session.report();
                    require(report.value("shared_video_subscribers").toInt() == 0,
                            "old video consumer still attached");
                    require(!recording->active() && !session.audio()->property("active").toBool()
                                && report.value("shared_audio_subscribers").toInt() == 0,
                            "old recording or PCM consumer still attached");
                    if (timestamp_fault)
                    {
                        const auto network = report.value("network").toObject();
                        require(network.value("timestamp_guard").toBool()
                                    && network.value("timestamp_fault").toString()
                                           == "forward_jump",
                                "transport failure cannot satisfy the timestamp fault oracle");
                    }
                    checkpoints.insert("fault", report);
                    stage = 2;
                    if (!external_sender)
                    {
                        sender.start();
                    }
                }
                else if (stage == 2 && session.phase() == "Playing"
                         && session.received_frames() > 10)
                {
                    const auto report = session.report();
                    const int source_instances = report.value("source_instances").toInt();
                    require(source_instances >= 2
                                && report.value("network").toObject().value("retries").toInt() <= 5,
                            "fresh input source not created within the retry budget");
                    recovered_source_instances = source_instances;
                    require(!mask->isVisible(), "mask did not clear for fresh input");
                    require(!recording->active(), "network recovery silently restarted recording");
                    if (timestamp_fault)
                    {
                        const auto network = report.value("network").toObject();
                        require(network.value("timestamp_guard").toBool()
                                    && network.value("timestamp_fault").toString().isEmpty(),
                                "fresh source inherited a timestamp fault");
                    }
                    require(!session.audio()->property("active").toBool(),
                            "Network recovery silently restarted the speaker");
                    checkpoints.insert("recovered", report);
                    if (qEnvironmentVariableIsSet("RKROBOT_TEST_RECOVERY_RESUME"))
                    {
                        session.toggleNetworkAudio();
                        session.startRecording();
                        stage = 21;
                        return;
                    }
                    if (external_sender)
                    {
                        stage = 20;
                    }
                    else
                    {
                        sender.stop();
                        stage = 3;
                    }
                }
                else if (stage == 21 && recording->phase() == "Recording"
                         && recording->report().value("encoded_video_buffers").toInt() > 60)
                {
                    require(session.audio()->property("active").toBool(),
                            "Manual audio resume failed");
                    require(session.stop_media_task(rkrobot::TaskKind::Recording) == "Accepted",
                            "Manual resumed recording stop rejected");
                    session.toggleNetworkAudio();
                    stage = 22;
                }
                else if (stage == 22 && recording->phase() == "Completed")
                {
                    checkpoints.insert("manual_resume", session.report());
                    stage = 20;
                }
                else if (stage == 20 && finish_after_recovery && session.phase() == "Playing")
                {
                    session.stop();
                    stopped.start();
                    stage = 4;
                }
                else if (stage == 20 && session.phase() == "Recovering")
                {
                    stage = 3;
                }
                else if (stage == 3 && session.phase() == "Recovering")
                {
                    session.stop();
                    stopped.start();
                    stage = 4;
                }
                else if (stage == 4 && stopped.elapsed() > 1200)
                {
                    const auto report = session.report();
                    require(session.phase() == "Idle"
                                && report.value("source_instances").toInt()
                                       == recovered_source_instances,
                            "cancelled pull restarted itself");
                    require(!report.value("network").toObject().value("recovering").toBool(),
                            "retry wait survived cancel");
                    checkpoints.insert("cancelled", report);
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
    QTimer::singleShot(0,
                       &app,
                       [&]
                       {
                           if (!external_sender)
                           {
                               sender.start();
                           }
                           session.start();
                           publish_status();
                       });
    const auto code = app.exec();
    session.shutdown();
    sender.stop();
    QJsonObject report{{"completed", completed},
                       {"recordings_directory", retain_recordings ? recordings.path() : QString{}},
                       {"stage", stage},
                       {"failure", failure},
                       {"checkpoints", checkpoints},
                       {"final", session.report()}};
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return code == 0 && completed ? 0 : 1;
}
