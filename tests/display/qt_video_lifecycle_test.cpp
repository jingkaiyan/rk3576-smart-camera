#include "qt_video_session.hpp"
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
    QString error;
    if (!session.check_dependencies(error))
    {
        QTextStream(stderr) << error << '\n';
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
        &app, &QCoreApplication::aboutToQuit, &session, &rkrobot::QtVideoSession::stop);
    QObject::connect(&session,
                     &rkrobot::QtVideoSession::failed,
                     &app,
                     []
                     {
                         QCoreApplication::exit(1);
                     });
    int stage = 0;
    bool completed = false;
    QElapsedTimer deadline;
    deadline.start();
    QTimer timer;
    QObject::connect(&timer,
                     &QTimer::timeout,
                     &app,
                     [&]
                     {
                         if (deadline.elapsed() > 15000)
                         {
                             QCoreApplication::exit(1);
                             return;
                         }
                         if (session.phase() != "Playing" || session.rendered_frames() < 8)
                         {
                             return;
                         }
                         if (stage == 0)
                         {
                             session.rotate();
                             session.toggleMirror();
                             if (session.rotation() != 90 || !session.mirrored())
                             {
                                 QCoreApplication::exit(1);
                                 return;
                             }
                             session.stop();
                             session.start();
                             ++stage;
                         }
                         else if (stage == 1)
                         {
                             session.stop();
                             session.start();
                             session.stop(); // Cancel before its render job executes.
                             session.start();
                             ++stage;
                         }
                         else
                         {
                             completed = true;
                             QCoreApplication::quit();
                         }
                     });
    timer.start(100);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const int result = app.exec();
    session.stop();
    auto report = session.report();
    report.insert("lifecycle_completed", completed);
    report.insert("stages_completed", stage);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && completed && report.value("passed").toBool() ? 0 : 1;
}
