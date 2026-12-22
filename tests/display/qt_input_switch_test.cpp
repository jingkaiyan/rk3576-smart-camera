#include "qt_input_controller.hpp"
#include "qt_video_session.hpp"
#include <QElapsedTimer>
#include <QDir>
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
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        throw std::runtime_error(detail);
    }
}
} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    rkrobot::QtVideoSession session("test");
    session.configure_detection(QDir::currentPath()
                                + "/models/yolo26n-rk3576-mixed-512-head/model.rknn");
    session.configure_recording({}, false); // No microphone or private user audio.
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML failed to load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface missing");
    session.attach(window, surface);
    auto* input = qobject_cast<rkrobot::QtInputController*>(session.input());
    require(input, "Input controller missing");
    int stage = 0;
    bool completed = false;
    QString failure;
    QJsonObject checkpoints;
    QElapsedTimer deadline;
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
                require(deadline.elapsed() < 50000, "Input switch test timed out");
                if (stage == 5)
                {
                    if (session.recording()->property("phase").toString() != "Recording")
                    {
                        return;
                    }
                    input->apply("camera", {});
                    require(!input->busy() && session.source() == "test",
                            "Recording did not block switch");
                    QMetaObject::invokeMethod(session.recording(), "stop");
                    ++stage;
                    return;
                }
                if (stage == 6)
                {
                    if (session.recording()->property("active").toBool())
                    {
                        return;
                    }
                    require(session.recording()->property("phase").toString() == "Completed",
                            "Silent recording failed");
                    session.takeSnapshot();
                    require(session.snapshot()->property("active").toBool(),
                            "Snapshot was not started");
                    input->apply("camera", {});
                    require(!input->busy() && session.source() == "test",
                            "Snapshot did not block switch");
                    ++stage;
                    return;
                }
                if (stage == 7 && session.snapshot()->property("active").toBool())
                {
                    return;
                }
                if (input->busy() || session.phase() != "Playing" || session.rendered_frames() < 8)
                {
                    return;
                }
                switch (stage)
                {
                case 0:
                {
                    session.toggleDetection();
                    require(session.detecting(), "NPU detection did not start");
                    const auto frames = session.received_frames();
                    input->apply("network", "http://unsupported.invalid/video");
                    require(!input->busy() && session.source() == "test"
                                && session.phase() == "Playing"
                                && session.received_frames() >= frames,
                            "Invalid URL disrupted working preview");
                    input->apply("unknown", {});
                    require(!input->busy() && session.source() == "test",
                            "Unknown input was accepted");
                    input->apply("test", {});
                    input->apply("camera", {}); // A second request cannot replace an in-flight one.
                    ++stage;
                    break;
                }
                case 1:
                {
                    require(session.source() == "test" && session.detecting(),
                            "Busy switch accepted or detection not restored");
                    auto* panel = window->findChild<QObject*>("inputPanel");
                    require(panel, "Input panel missing");
                    QMetaObject::invokeMethod(panel, "refresh");
                    panel->setProperty("visible", true);
                    ++stage;
                    break;
                }
                case 2:
                    // Export only the synthetic source, never a camera screenshot.
                    if (argc > 1)
                    {
                        require(window->grabWindow().save(QString::fromLocal8Bit(argv[1])),
                                "Panel screenshot failed");
                    }
                    window->findChild<QObject*>("inputPanel")->setProperty("visible", false);
                    input->apply("camera", {});
                    ++stage;
                    break;
                case 3:
                    if (session.report().value("detection").toObject().value("rga_calls").toDouble()
                        == 0)
                    {
                        return;
                    }
                    checkpoints.insert("camera", session.report());
                    require(session.source() == "camera" && session.detecting(),
                            "Camera or detection switch failed");
                    input->apply("test", {});
                    ++stage;
                    break;
                case 4:
                    require(session.source() == "test" && session.detecting(),
                            "Test source or detection restore failed");
                    session.startRecording();
                    ++stage;
                    break;
                case 7:
                    require(session.snapshot()->property("phase").toString() == "Completed",
                            "Snapshot save failed");
                    input->apply("network", "srt://127.0.0.1:19999?mode=caller");
                    ++stage;
                    break;
                case 8:
                    require(session.source() == "test"
                                && input->detail().contains(QString::fromUtf8("已恢复")),
                            "Failed network source was not rolled back");
                    require(session.detecting(), "Detection did not recover after network failure");
                    if (argc > 2)
                    {
                        input->apply("network", QString::fromLocal8Bit(argv[2]));
                        ++stage;
                    }
                    else
                    {
                        completed = true;
                        QCoreApplication::quit();
                    }
                    break;
                case 9:
                    if (session.report().value("detection").toObject().value("rga_calls").toDouble()
                        == 0)
                    {
                        return;
                    }
                    checkpoints.insert("network", session.report());
                    require(session.source() == "network" && session.detecting(),
                            "Live network or detection switch failed");
                    require(session.report().value("network").toObject().value("decoder").toString()
                                == "mppvideodec",
                            "Network decoder is not MPP");
                    input->apply("test", {});
                    ++stage;
                    break;
                case 10:
                    require(session.source() == "test" && session.detecting(),
                            "Network to local restore failed");
                    completed = true;
                    QCoreApplication::quit();
                    break;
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
    report.insert("input_checkpoints", checkpoints);
    report.insert("input_switch_completed", completed);
    report.insert("input_switch_stage", stage);
    report.insert("input_switch_failure", failure);
    report.insert("input_switch_detail", input->detail());
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && completed ? 0 : 1;
}
