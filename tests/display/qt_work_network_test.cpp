#include "qt_video_session.hpp"
#include "qt_publish_controller.hpp"
#include <QGuiApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTimer>
#include <algorithm>
#include <gst/gst.h>

namespace
{
bool save(const QString& path, const QJsonObject& value)
{
    QSaveFile file(path);
    const auto data = QJsonDocument(value).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
}

int main(int argc, char** argv)
{
    if (argc != 4)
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
    const QString endpoint = QString::fromLocal8Bit(argv[1]);
    const QString model = QString::fromLocal8Bit(argv[2]);
    const QString path = QString::fromLocal8Bit(argv[3]);
    gst_init(nullptr, nullptr);
    rkrobot::QtVideoSession session("camera");
    session.configure_camera_profile("1080p60");
    session.configure_recording({}, false);
    session.configure_detection(model, "split", "auto");
    QString error;
    if (!session.check_dependencies(error))
    {
        return 2;
    }
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    auto* window = engine.rootObjects().isEmpty()
                       ? nullptr : qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    if (!surface || !publisher)
    {
        return 2;
    }
    session.attach(window, surface);
    enum class Stage { Preview, Detection, Publishing, WaitFault, Observe, Complete };
    Stage stage = Stage::Preview;
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer timer;
    timer.setInterval(100);
    qint64 last_frames = 0, last_progress = 0, fault_started = 0;
    qint64 max_gap = 0;
    double max_age = 0;
    QString failure;
    QJsonObject begin, end;
    QObject::connect(&timer, &QTimer::timeout, &app, [&]
    {
        const auto report = session.report();
        const auto detection = report.value("detection").toObject();
        const auto frames = detection.value("frames").toInt();
        auto fail = [&](const QString& reason)
        {
            failure = reason;
            app.quit();
        };
        if (elapsed.elapsed() > 90000 || session.phase() == "Error"
            || !detection.value("error").toString().isEmpty())
        {
            fail("Source/model failure or test deadline");
            return;
        }
        if (stage == Stage::Preview && session.rendered_frames() >= 60)
        {
            session.toggleDetection();
            stage = Stage::Detection;
        }
        else if (stage == Stage::Detection && frames >= 20)
        {
            session.startPublishing(endpoint, 12000000, 60, false);
            stage = Stage::Publishing;
        }
        else if (stage == Stage::Publishing && publisher->phase() == "Publishing"
                 && publisher->video_buffers() >= 120)
        {
            stage = Stage::WaitFault;
            last_frames = frames;
            last_progress = elapsed.elapsed();
        }
        if (stage == Stage::WaitFault || stage == Stage::Observe)
        {
            const auto gap = elapsed.elapsed() - last_progress;
            max_gap = std::max(max_gap, gap);
            max_age = std::max(max_age, detection.value("frame_age_ms").toDouble());
            if (frames > last_frames)
            {
                last_frames = frames;
                last_progress = elapsed.elapsed();
            }
            if (gap > 500 || !detection.value("active").toBool()
                || detection.value("rate_limit").toInt() == 0)
            {
                fail("Local perception stopped during network failure");
                return;
            }
        }
        if (stage == Stage::WaitFault
            && (publisher->phase() == "Recovering" || publisher->phase() == "Error"))
        {
            begin = report;
            fault_started = elapsed.elapsed();
            stage = Stage::Observe;
        }
        if (stage == Stage::Observe && elapsed.elapsed() - fault_started >= 15000)
        {
            end = report;
            end.insert("window_ms", elapsed.elapsed() - fault_started);
            stage = Stage::Complete;
            app.quit();
        }
        if (!save(path + ".checkpoint",
                  {{"stage", int(stage)}, {"detection_frames", frames},
                   {"publisher_phase", publisher->phase()}}))
        {
            fail("Checkpoint write failed");
        }
    });
    timer.start();
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    app.exec();
    session.shutdown();
    const auto final = session.report();
    const auto seconds = end.value("window_ms").toDouble() / 1000;
    auto delta = [&](const char* group, const char* field)
    {
        return end.value(group).toObject().value(field).toDouble()
               - begin.value(group).toObject().value(field).toDouble();
    };
    const auto infer = seconds > 0 ? delta("detection", "frames") / seconds : 0;
    const auto capture = seconds > 0 ? delta("camera_pool", "capture_frames") / seconds : 0;
    const auto gaps = delta("camera_pool", "sequence_gaps");
    const auto display = seconds > 0
        ? (end.value("rendered_frames").toDouble() - begin.value("rendered_frames").toDouble()) / seconds
        : 0;
    const bool passed = stage == Stage::Complete && failure.isEmpty() && infer >= 25
                        && capture >= 59 && display >= 55 && gaps == 0 && max_age <= 500
                        && final.value("errors").toInt(-1) == 0
                        && final.value("camera_format_restored").toBool()
                        && final.value("shared_video_subscribers").toInt(-1) == 0;
    return save(path, {{"passed", passed}, {"failure", failure},
                       {"expected_network_fault", true}, {"inference_fps", infer},
                       {"capture_fps", capture}, {"display_fps", display}, {"capture_gaps", gaps},
                       {"max_progress_gap_ms", max_gap}, {"max_frame_age_ms", max_age},
                       {"begin", begin}, {"end", end}, {"final", final}})
                   && passed ? 0 : 1;
}
