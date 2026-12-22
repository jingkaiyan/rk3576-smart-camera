#include "qt_video_session.hpp"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTimer>
#include <gst/gst.h>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool valid, const char* detail)
{
    if (!valid)
    {
        throw std::runtime_error(detail);
    }
}

QQuickItem* visual_item(QQuickItem* root, const QString& name)
{
    if (!root || root->objectName() == name)
    {
        return root;
    }
    for (auto* child : root->childItems())
    {
        if (auto* found = visual_item(child, name))
        {
            return found;
        }
    }
    return nullptr;
}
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
    try
    {
        rkrobot::QtVideoSession session("camera");
        for (const auto* profile : {"720p", "1080p", "4k", "1080p60", "4k30", "4k60"})
        {
            require(session.selectCameraProfile(profile), "Idle profile rejected");
        }
        require(session.selectCameraProfile("4k"), "Idle native selection rejected");
        require(!session.selectCameraProfile("1080p ! invalid"), "Invalid profile accepted");
        require(session.camera_profile_name() == "4k", "Rejected selection changed profile");
        require(session.selectCameraProfile("1080p"), "Idle full-HD selection rejected");
        QString error;
        require(session.check_dependencies(error), "Runtime dependencies unavailable");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML did not load");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
        auto* button = window ? visual_item(window->contentItem(), "cameraProfile-4k") : nullptr;
        require(surface && button, "Video surface or profile control missing");
        require(visual_item(window->contentItem(), "cameraProfile-1080p60")
                    && visual_item(window->contentItem(), "cameraProfile-4k30")
                    && visual_item(window->contentItem(), "cameraProfile-4k60"),
                "High-rate QML controls missing");
        session.attach(window, surface);
        window->resize(1024, 600);
        window->show();
        bool passed = false;
        QTimer::singleShot(500, &session, &rkrobot::QtVideoSession::start);
        QTimer::singleShot(
            4500,
            &app,
            [&]
            {
                try
                {
                    require(session.phase() == "Playing", "Camera did not play");
                    require(session.capture_resolution().contains("1920"),
                            "Actual resolution not exposed");
                    require(!session.camera_profile_editable() && !button->isEnabled(),
                            "Busy control enabled");
                    require(!session.selectCameraProfile("4k30"),
                            "Live profile changed without teardown");
                    require(session.camera_profile_name() == "1080p",
                            "Busy rejection changed profile");
                    require(session.rendered_frames() > 20, "No rendered camera frames");
                    session.shutdown();
                    require(session.camera_profile_editable(), "Stopped profile did not unlock");
                    passed = true;
                }
                catch (const std::exception& failure)
                {
                    std::cerr << failure.what() << '\n';
                }
                app.quit();
            });
        app.exec();
        session.shutdown();
        require(passed, "Camera profile UI contract failed");
        std::cout << "Camera profile idle/busy/QML/actual-resolution contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
