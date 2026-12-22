#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include "qt_audio_playback.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <stdexcept>

void require(bool value, const char* detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}

int main(int argc, char* argv[])
{
    if (argc != 3 && argc != 4)
    {
        return 2;
    }
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    rkrobot::QtVideoSession session("network");
    session.configure_network(QString::fromLocal8Bit(argv[1]));
    session.configure_recording(QString::fromLocal8Bit(argv[2]),
                                true); // Must never open MIC for a network source.
    session.configure_detection(QDir::currentPath()
                                + "/models/yolo26n-rk3576-mixed-512-head/model.rknn");
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    auto* audio = qobject_cast<rkrobot::QtAudioPlayback*>(session.audio());
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML failed to load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface missing");
    session.attach(window, surface);
    const bool loss_mode = argc == 4 && QString::fromLocal8Bit(argv[3]) == "loss";
    bool loss_ready = false;
    int stage = 0;
    bool completed = false;
    QString failure;
    QJsonObject checkpoints;
    QElapsedTimer deadline, phase;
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
                require(deadline.elapsed() < 45000, "Network AV test timed out");
                if (loss_mode && stage == 1 && session.phase() == "Error")
                {
                    require(!audio->active() && !recording->active(),
                            "Transport loss leaked playback or recording");
                    checkpoints.insert("loss", session.report());
                    completed = true;
                    QCoreApplication::quit();
                    return;
                }
                require(session.phase() != "Error", "Network source failed");
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10)
                {
                    require(!audio->active(),
                            "Network audio unexpectedly started without an action");
                    session.toggleDetection();
                    session.toggleNetworkAudio();
                    require(audio->active(), "Network speaker could not start");
                    session.startRecording();
                    phase.start();
                    ++stage;
                }
                else if (stage == 1)
                {
                    require(recording->phase() != "Error", "Network recorder failed");
                    require(audio->active(), "Network speaker stopped unexpectedly");
                    if (loss_mode)
                    {
                        if (!loss_ready && phase.elapsed() > 2000
                            && recording->phase() == "Recording")
                        {
                            loss_ready = true;
                            QTextStream(stdout) << "NETWORK_AV_READY\n" << Qt::flush;
                        }
                        return;
                    }
                    if (phase.elapsed() < 3500 || recording->phase() != "Recording")
                    {
                        return;
                    }
                    checkpoints.insert("concurrent", session.report());
                    require(session.report().value("shared_audio_subscribers").toInt() == 2,
                            "Network audio was not shared by playback and recording");
                    session.toggleNetworkAudio(); // Muting must not stop the recording.
                    require(!audio->active() && recording->active(), "Muting stopped the recorder");
                    phase.restart();
                    ++stage;
                }
                else if (stage == 2)
                {
                    if (phase.elapsed() < 1500)
                    {
                        return;
                    }
                    session.toggleNetworkAudio();
                    require(audio->active(), "Network audio could not restart");
                    recording->stop();
                    ++stage;
                }
                else if (stage == 3 && !recording->active())
                {
                    require(recording->phase() == "Completed", "Network recording did not commit");
                    require(recording->report().value("audio_source").toString() == "network_pcm",
                            "Recorder used the wrong audio source");
                    require(recording->report().value("timestamp_errors").toDouble() == 0,
                            "Recorded timestamps regressed");
                    checkpoints.insert("recorded", session.report());
                    session.startRecording(); // Closing the preview must not destroy a recording
                                              // owner.
                    phase.restart();
                    ++stage;
                }
                else if (stage == 4 && phase.elapsed() > 1500 && recording->phase() == "Recording")
                {
                    session.stop();
                    require(!audio->active() && recording->active(),
                            "Stopping preview released the network recording owner");
                    phase.restart();
                    ++stage;
                }
                else if (stage == 5 && phase.elapsed() > 1500)
                {
                    recording->stop();
                    ++stage;
                }
                else if (stage == 6 && !recording->active())
                {
                    require(recording->phase() == "Completed",
                            "Background network recording failed");
                    require(session.report().value("source_instances").toInt() == 1,
                            "A second transport owner was created");
                    completed = true;
                    QCoreApplication::quit();
                }
            }
            catch (const std::exception& error)
            {
                failure = QString::fromUtf8(error.what());
                QCoreApplication::exit(1);
            }
        });
    timer.start(100);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const auto result = app.exec();
    session.shutdown();
    auto report = session.report();
    report.insert("network_av_completed", completed);
    report.insert("network_av_stage", stage);
    report.insert("network_av_error", failure);
    report.insert("network_av_checkpoints", checkpoints);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && completed ? 0 : 1;
}
