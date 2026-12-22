#include "qt_video_session.hpp"
#include "qt_input_controller.hpp"
#include "qt_publish_controller.hpp"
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

namespace
{
void require(bool value, const char* detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}
} // namespace

int main(int argc, char* argv[])
{
    if (argc < 2)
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
    rkrobot::QtVideoSession session("test");
    session.configure_recording({}, false);
    session.configure_detection(QDir::currentPath()
                                + "/models/yolo26n-rk3576-mixed-512-head/model.rknn");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML load failed");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface missing");
    session.attach(window, surface);
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    auto* input = qobject_cast<rkrobot::QtInputController*>(session.input());
    int stage = 0;
    bool completed = false;
    bool preview_stopped = false;
    bool preview_restarted = false;
    qulonglong stopped_count = 0;
    QString failure;
    QJsonObject checkpoints;
    QElapsedTimer deadline, publishing;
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
                require(deadline.elapsed() < 70000, "Publish test timeout");
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 8)
                {
                    window->findChild<QObject*>("publishPanel")->setProperty("visible", true);
                    ++stage;
                }
                else if (stage == 1)
                {
                    if (argc > 2)
                    {
                        require(window->grabWindow().save(QString::fromLocal8Bit(argv[2])),
                                "Synthetic screenshot failed");
                    }
                    window->findChild<QObject*>("publishPanel")->setProperty("visible", false);
                    input->apply("camera", {});
                    ++stage;
                }
                else if (stage == 2 && !input->busy() && session.phase() == "Playing"
                         && session.rendered_frames() > 8)
                {
                    session.toggleDetection();
                    session.startPublishing("https://invalid.example", 1000000, 15, false);
                    require(!publisher->active() && session.phase() == "Playing",
                            "Invalid endpoint disrupted preview");
                    session.startPublishing(QString::fromLocal8Bit(argv[1]), 1, 15, false);
                    require(!publisher->active(), "Invalid bitrate was accepted");
                    session.startPublishing(QString::fromLocal8Bit(argv[1]), 1000000, 15, false);
                    ++stage;
                }
                else if (stage == 3)
                {
                    require(publisher->phase() != "Error", "Publish startup failed");
                    if (publisher->phase() != "Publishing" || publisher->video_buffers() < 30)
                    {
                        return;
                    }
                    input->apply("test", {});
                    require(session.source() == "camera" && !input->busy(),
                            "Publishing did not block source switch");
                    session.startRecording();
                    require(!session.recording()->property("active").toBool(),
                            "Publishing did not block recording");
                    session.takeSnapshot();
                    publishing.start();
                    QTextStream(stdout) << "PUBLISHING\n" << Qt::flush;
                    ++stage;
                }
                else if (stage == 4)
                {
                    require(publisher->phase() == "Publishing",
                            "Continuous publication ended early");
                    if (publishing.elapsed() > 3000 && !preview_stopped)
                    {
                        stopped_count = publisher->video_buffers();
                        session.stop();
                        preview_stopped = true;
                    }
                    if (publishing.elapsed() > 5000 && !preview_restarted)
                    {
                        require(publisher->video_buffers() > stopped_count + 10,
                                "Stopping preview stopped publisher");
                        session.start();
                        preview_restarted = true;
                    }
                    if (preview_restarted && session.phase() == "Playing" && !session.detecting())
                    {
                        session.toggleDetection();
                    }
                    if (publishing.elapsed() < 27000)
                    {
                        return;
                    }
                    require(session.phase() == "Playing", "Preview did not resume");
                    require(session.snapshot()->property("phase").toString() == "Completed",
                            "Concurrent snapshot failed");
                    require(session.report().value("source_instances").toInt() == 2,
                            "Preview restart created another capture owner");
                    require(session.detecting(), "Detection did not resume with preview");
                    checkpoints.insert("continuous", session.report());
                    publisher->stop();
                    ++stage;
                }
                else if (stage == 5 && !publisher->active())
                {
                    require(publisher->phase() == "Stopped", "Publish stop failed");
                    session.startPublishing(
                        "srt://127.0.0.1:19981?mode=caller", 1000000, 15, false);
                    ++stage;
                }
                else if (stage == 6 && !publisher->active())
                {
                    require(publisher->phase() == "Error" && session.phase() == "Playing",
                            "Transport failure disrupted preview");
                    checkpoints.insert("failed_connection", publisher->report());
                    session.startPublishing(QString::fromLocal8Bit(argv[1]), 2500000, 30, false);
                    ++stage;
                }
                else if (stage == 7)
                {
                    require(publisher->phase() != "Error", "Publication restart failed");
                    if (publisher->phase() != "Publishing" || publisher->video_buffers() < 30)
                    {
                        return;
                    }
                    checkpoints.insert("restarted", publisher->report());
                    publisher->stop();
                    ++stage;
                }
                else if (stage == 8 && !publisher->active())
                {
                    completed = publisher->phase() == "Stopped";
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
    report.insert("publish_test_completed", completed);
    report.insert("publish_test_stage", stage);
    report.insert("publish_test_error", failure);
    report.insert("publish_checkpoints", checkpoints);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && completed ? 0 : 1;
}
