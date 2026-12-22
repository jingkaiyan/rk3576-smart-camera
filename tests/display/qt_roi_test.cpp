#include "qt_video_session.hpp"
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
#include <limits>
#include <stdexcept>

void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

int main(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    const QString source = argc > 1 ? QString::fromLocal8Bit(argv[1]) : "test";
    if (source != "test" && source != "camera")
    {
        return 2;
    }
    rkrobot::QtVideoSession session(source);
    const QString journal_path =
        argc > 2
            ? QString::fromLocal8Bit(argv[2])
            : QDir::currentPath() + "/build/event-log-" + source + ".sqlite";
    session.configure_event_log(journal_path);
    session.configure_detection(QDir::currentPath()
                                + "/models/yolo26n-rk3576-mixed-512-head/model.rknn");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML failed to load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface missing");
    session.attach(window, surface);
    QElapsedTimer elapsed;
    elapsed.start();
    int stage = 0;
    QString error;
    QJsonObject checkpoint;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                require(elapsed.elapsed() < 25000, "ROI test timed out");
                require(session.phase() != "Error", "Preview failed");
                const auto detection = session.report().value("detection").toObject();
                require(detection.value("error").toString().isEmpty(), "NPU detection failed");
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10)
                {
                    require(!session.roi().value("enabled").toBool(), "ROI was enabled by default");
                    require(!session.toggleRoiCapture(), "Automatic capture armed without ROI");
                    require(!session.configureRoi(0, 0, 2, 1), "Invalid ROI accepted");
                    require(
                        !session.configureRoi(0, 0, std::numeric_limits<double>::quiet_NaN(), 1),
                        "NaN ROI accepted");
                    require(session.configureRoi(.2, .15, .6, .7), "Valid ROI rejected");
                    session.toggleRoi();
                    session.toggleDetection();
                    ++stage;
                }
                else if (stage == 1 && detection.value("frames").toDouble() > 30
                         && session.roi().value("phase").toString() != "Waiting")
                {
                    auto* region = window->findChild<QQuickItem*>("roiRegionBox");
                    require(region && region->isVisible() && region->width() > 10,
                            "ROI region not displayed");
                    require(session.toggleRoiCapture(), "Automatic capture did not arm");
                    require(session.roi_capture()->property("enabled").toBool(),
                            "Arm state missing");
                    const auto journal = session.report().value("event_log").toObject();
                    require(journal.value("phase").toString() == (argc > 2 ? "Error" : "Ready"),
                            "Unexpected event journal status");
                    checkpoint = session.report();
                    session.rotate();
                    session.toggleMirror();
                    ++stage;
                }
                else if (stage == 2 && detection.value("frames").toDouble() > 45)
                {
                    session.toggleDetection();
                    require(!session.roi_capture()->property("enabled").toBool(),
                            "Stop retained automatic capture");
                    require(session.roi().value("phase").toString() == "Waiting",
                            "Stopped detection retained occupancy");
                    session.stop();
                    session.configure_source(source, {});
                    require(!session.roi().value("enabled").toBool(),
                            "Source reconfiguration retained armed region");
                    ++stage;
                    app.quit();
                }
            }
            catch (const std::exception& failure)
            {
                error = QString::fromUtf8(failure.what());
                app.exit(1);
            }
        });
    timer.start(50);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const int result = app.exec();
    session.shutdown();
    auto report = session.report();
    report.insert("roi_test_stage", stage);
    report.insert("roi_test_error", error);
    report.insert("roi_test_completed", stage == 3 && error.isEmpty());
    report.insert("roi_live_checkpoint", checkpoint);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && stage == 3 ? 0 : 1;
}
