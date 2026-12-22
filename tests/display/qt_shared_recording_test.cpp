#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <algorithm>

int main(int argc, char* argv[])
{
    if ((argc != 3 && argc != 4) || (QString(argv[1]) != "camera" && QString(argv[1]) != "test")
        || (argc == 4 && QString(argv[3]) != "close-during-recording"))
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
    const bool close_during_recording = argc == 4;
    gst_init(nullptr, nullptr);
    const QDir output(QString::fromLocal8Bit(argv[2]));
    if (!output.exists())
    {
        return 2;
    }
    rkrobot::QtVideoSession session(QString::fromLocal8Bit(argv[1]));
    const auto camera_profile = qEnvironmentVariable("RKROBOT_TEST_CAMERA_PROFILE", "1080p");
    if (QString(argv[1]) == "camera" && !session.selectCameraProfile(camera_profile))
    {
        return 2;
    }
    session.configure_snapshot(output.absolutePath());
    session.configure_recording(output.absolutePath(), false); // Synthetic silence, never MIC.
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    const auto detection_model = qEnvironmentVariable("RKROBOT_TEST_DETECT_MODEL");
    session.configure_detection(detection_model);
    bool detection_started = false;
    QObject::connect(
        &session,
        &rkrobot::QtVideoSession::changed,
        &session,
        [&]
        {
            if (!detection_model.isEmpty() && !detection_started && session.phase() == "Playing")
            {
                detection_started = true;
                QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::toggleDetection);
            }
        });
    QString error;
    if (!recording || !session.check_dependencies(error))
    {
        return 1;
    }
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    if (engine.rootObjects().isEmpty())
    {
        return 1;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    if (!surface)
    {
        return 1;
    }
    session.attach(window, surface);
    QObject::connect(
        &app, &QCoreApplication::aboutToQuit, &session, &rkrobot::QtVideoSession::shutdown);
    QObject::connect(&session,
                     &rkrobot::QtVideoSession::failed,
                     &app,
                     []
                     {
                         QCoreApplication::exit(1);
                     });
    QElapsedTimer elapsed;
    elapsed.start();
    int stage = 0;
    bool snapshot_requested = false;
    int peak_subscribers = 0;
    qulonglong preview_mark = 0;
    qint64 encoded_mark = 0;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            if (elapsed.elapsed() > 20000 || recording->phase() == "Error")
            {
                QCoreApplication::exit(1);
                return;
            }
            peak_subscribers = std::max(peak_subscribers,
                                        session.report().value("shared_video_subscribers").toInt());
            switch (stage)
            {
            case 0:
                if (session.phase() == "Playing" && session.rendered_frames() >= 10)
                {
                    preview_mark = session.rendered_frames();
                    session.startRecording();
                    ++stage;
                }
                break;
            case 1:
                // Recorder startup is asynchronous. Capture only after its branch
                // exists so this test exercises all five subscribers together.
                if (!snapshot_requested && recording->phase() == "Recording")
                {
                    session.takeSnapshot();
                    snapshot_requested = true;
                    peak_subscribers =
                        std::max(peak_subscribers,
                                 session.report().value("shared_video_subscribers").toInt());
                }
                if (recording->phase() == "Recording"
                    && session.rendered_frames() > preview_mark + 15)
                {
                    if (close_during_recording)
                    {
                        stage = 8;
                        QCoreApplication::quit();
                        break;
                    }
                    recording->stop();
                    ++stage;
                }
                break;
            case 2:
                if (recording->phase() == "Completed")
                {
                    preview_mark = session.rendered_frames();
                    session.startRecording();
                    ++stage;
                }
                break;
            case 3:
                if (recording->phase() == "Recording"
                    && session.rendered_frames() > preview_mark + 10)
                {
                    encoded_mark =
                        recording->report().value("encoded_video_buffers").toVariant().toLongLong();
                    session.stop();
                    ++stage;
                }
                break;
            case 4:
                if (recording->report().value("encoded_video_buffers").toVariant().toLongLong()
                    > encoded_mark + 4)
                {
                    session.start();
                    ++stage;
                }
                break;
            case 5:
                if (session.phase() == "Playing" && session.rendered_frames() >= 10)
                {
                    recording->stop();
                    ++stage;
                }
                break;
            case 6:
                if (recording->phase() == "Completed")
                {
                    ++stage;
                    QCoreApplication::quit();
                }
                break;
            }
        });
    timer.start(100);
    QTimer::singleShot(
        session.direct_display() ? 750 : 0, &session, &rkrobot::QtVideoSession::start);
    const int result = app.exec();
    session.shutdown();
    auto report = session.report();
    const auto media = report.value("recording").toObject();
    const bool completed = close_during_recording
                               ? stage == 8 && media.value("completed").toInt() == 1
                               : stage == 7 && media.value("completed").toInt() == 2;
    const auto detection = report.value("detection").toObject();
    const bool detection_passed =
        detection_model.isEmpty()
        || (detection.value("frames").toInt() > 0 && detection.value("error").toString().isEmpty()
            && peak_subscribers >= 3);
    const auto snapshot = report.value("snapshot").toObject();
    const bool snapshot_passed = snapshot.value("completed").toInt() == 1
                                 && snapshot.value("phase").toString() == "Completed";
    const bool passed = snapshot_passed && detection_passed && result == 0
                        && completed && !media.value("microphone").toBool()
                        && media.value("timestamp_errors").toInt() == 0
                        && report.value("source_instances").toInt() == 1 && peak_subscribers >= 2
                        && report.value("shared_video_delivery_errors").toInt() == 0
                        && report.value("camera_format_restored").toBool();
    report.insert("shared_snapshot_passed", snapshot_passed);
    report.insert("shared_recording_passed", passed);
    report.insert("completed_stages", stage);
    report.insert("close_during_recording", close_during_recording);
    report.insert("peak_subscribers", peak_subscribers);
    QSaveFile file(output.filePath("shared-recording-result.json"));
    if (!file.open(QIODevice::WriteOnly))
    {
        return 1;
    }
    const auto data = QJsonDocument(report).toJson();
    if (file.write(data) != data.size() || !file.commit())
    {
        return 1;
    }
    QTextStream(stdout) << data;
    return passed ? 0 : 1;
}
