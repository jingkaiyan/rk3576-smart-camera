#include "qt_video_session.hpp"
#include "qt_recording_controller.hpp"
#include <QGuiApplication>
#include <QSurfaceFormat>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QQuickItem>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QDir>
#include <QTextStream>
#include <csignal>
#include <algorithm>
#include <gst/gst.h>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || argc > 4)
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
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    const QDir directory(QString::fromLocal8Bit(argv[1]));
    if (!directory.isAbsolute() || !QDir().mkpath(directory.absolutePath()))
    {
        return 2;
    }
    rkrobot::QtVideoSession session("camera");
    session.configure_camera_profile("1080p60");
    const bool detection_enabled = argc >= 3;
    bool duration_valid = true;
    const unsigned seconds = argc == 4 ? QString::fromLocal8Bit(argv[3]).toUInt(&duration_valid) : 72;
    if (!duration_valid || seconds < 72 || seconds > 900)
        return 2;
    const qint64 duration_ms = qint64(seconds) * 1000;
    session.configure_recording(directory.absolutePath(), false, (seconds > 72 ? 2048ull : 256ull) * 1024 * 1024);
    if (detection_enabled)
        session.configure_detection(QString::fromLocal8Bit(argv[2]), "split", "auto");
    auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
    if (!recording || !recording->set_recording_policy(true, 20, false, 20, 7))
    {
        return 2;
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
    QElapsedTimer elapsed;
    elapsed.start();
    QJsonArray samples;
    bool started = false, stopping = false;
    qint64 last_frames = 0, last_progress = 0, max_progress_gap = 0, last_sample = 0;
    bool detection_starved = false;
    QTimer timer;
    QObject::connect(&timer,
                     &QTimer::timeout,
                     &app,
                     [&]
                     {
                         const auto ms = elapsed.elapsed();
                         if (detection_enabled && !session.detecting() && ms >= 2000
                             && session.phase() == "Playing")
                             session.toggleDetection();
                         if (!started && ms >= 5000 && session.phase() == "Playing")
                         {
                             started = true;
                             session.startRecording();
                         }
                         if (!stopping && ms >= duration_ms - 7000)
                         {
                             stopping = true;
                             session.stop_media_task(rkrobot::TaskKind::Recording);
                         }
                         const auto report = session.report();
                         const auto rec = report.value("recording").toObject();
                         const auto detection = report.value("detection").toObject();
                         const auto frames = detection.value("frames").toInt();
                         if (detection_enabled && detection.value("ready").toBool() && !stopping)
                         {
                             if (!last_progress)
                                 last_progress = ms;
                             max_progress_gap = std::max(max_progress_gap, ms - last_progress);
                             if (frames > last_frames)
                             {
                                 last_frames = frames;
                                 last_progress = ms;
                             }
                             if (ms - last_progress > 500)
                                 detection_starved = true;
                         }
                         if (ms - last_sample < 1000 && !interrupted && session.phase() != "Error")
                             return;
                         last_sample = ms;
                         const auto atomic = report.value("drm_preview").toObject()
                                                 .value("unified_atomic").toObject();
                         const auto input_ns = static_cast<guint64>(atomic.value("presented_input_clock_ns").toDouble());
                         const auto now_ns = gst_util_get_timestamp();
                         const QJsonValue display_age = input_ns && now_ns >= input_ns
                             ? QJsonValue(double(now_ns - input_ns) / 1000000.0)
                             : QJsonValue(QJsonValue::Null);
                         const QJsonObject sample{
                             {"ms", ms},
                             {"display_input_age_ms", display_age},
                             {"display_pending", atomic.value("pending_frames")},
                             {"display_in_flight", atomic.value("in_flight")},
                             {"received", report.value("received_frames")},
                             {"rendered", report.value("rendered_frames")},
                             {"phase", session.phase()},
                             {"record_phase", rec.value("phase")},
                             {"record_video", rec.value("encoded_video_buffers")},
                             {"record_bitrate", rec.value("encoding_bitrate")},
                             {"record_errors", rec.value("failure_reason")},
                             {"detection", detection},
                             {"capture_pool", report.value("camera_pool")}};
                         samples.append(sample);
                         QTextStream(stdout)
                             << "qt_sample=" << QJsonDocument(sample).toJson(QJsonDocument::Compact)
                             << Qt::endl;
                         if (interrupted || ms >= duration_ms || session.phase() == "Error")
                         {
                             app.quit();
                         }
                     });
    timer.start(100);
    QTimer::singleShot(750, &session, &rkrobot::QtVideoSession::start);
    QObject::connect(
        &app, &QCoreApplication::aboutToQuit, &session, &rkrobot::QtVideoSession::shutdown);
    app.exec();
    session.shutdown();
    const auto report = session.report();
    QSaveFile file(directory.filePath("qt-weak-network.json"));
    if (!file.open(QIODevice::WriteOnly))
    {
        return 1;
    }
    file.write(QJsonDocument(QJsonObject{{"samples", samples}, {"final", report},
        {"detection_enabled", detection_enabled}, {"detection_starved", detection_starved},
        {"max_detection_progress_gap_ms", max_progress_gap}}).toJson());
    if (!file.commit())
    {
        return 1;
    }
    return session.phase() == "Error" || detection_starved ? 1 : 0;
}
