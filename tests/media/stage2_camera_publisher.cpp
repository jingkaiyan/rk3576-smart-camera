#include "qt_video_session.hpp"
#include "qt_publish_controller.hpp"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QQuickItem>
#include <QSurfaceFormat>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QFile>
#include <gst/gst.h>
#include <fstream>
#include <iostream>
#include <thread>

int main(int argc, char** argv)
{
    if (argc != 2)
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
    rkrobot::QtVideoSession session("camera");
    session.configure_camera_profile("1080p60");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    if (engine.rootObjects().isEmpty())
    {
        return 3;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    session.attach(window, window->findChild<QQuickItem*>("videoSurface"));
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    session.start();
    const QString folder = QString::fromLocal8Bit(argv[1]);
    bool started = false;
    bool ready = false;
    QElapsedTimer time;
    time.start();
    while (time.elapsed() < 600000 && !QFile::exists(folder + "/stop"))
    {
        QCoreApplication::processEvents();
        if (!started && session.phase() == "Playing" && session.rendered_frames() > 120)
        {
            session.startPublishing("srt://127.0.0.1:19857?mode=caller&latency=80", 2500000, 60, true);
            started = true;
        }
        if (publisher->phase() == "Error")
        {
            break;
        }
        if (!ready && publisher->video_buffers() > 45 && publisher->audio_buffers() > 45)
        {
            ready = true;
            std::ofstream output((folder + "/ready.json").toStdString());
            output << QJsonDocument(session.report()).toJson().constData();
            std::cout << "PUBLISHING" << std::endl;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    session.shutdown();
    std::ofstream output((folder + "/publisher.json").toStdString());
    output << QJsonDocument(session.report()).toJson().constData();
    return ready ? 0 : 4;
}
