#include "drm_writeback.hpp"
#include "third_party/qt-qpa-5.15.13/qplatformnativeinterface.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTimer>
#include <QJsonDocument>
#include <iostream>
#include <atomic>

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return 2;
    }
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat f;
    f.setRenderableType(QSurfaceFormat::OpenGLES);
    f.setVersion(2, 0);
    f.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(f);
    QGuiApplication app(argc, argv);
    QQmlApplicationEngine engine;
    engine.loadData("import QtQuick 2.15\nimport QtQuick.Window 2.15\nWindow { visible:true; "
                    "visibility:Window.FullScreen; color: '#205080'; Rectangle { "
                    "x:100;y:100;width:200;height:150;color:'#e02030' } "
                    "Rectangle{x:500;y:100;width:200;height:150;color:'#30c040'} }");
    if (engine.rootObjects().isEmpty())
    {
        return 1;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    std::atomic<bool> done{false};
    bool passed = false;
    QObject::connect(
        window,
        &QQuickWindow::frameSwapped,
        window,
        [&]
        {
            if (done.exchange(true))
            {
                return;
            }
            try
            {
                auto* native = QGuiApplication::platformNativeInterface();
                const int fd =
                    int(reinterpret_cast<qintptr>(native->nativeResourceForIntegration("dri_fd")));
                const unsigned crtc = unsigned(reinterpret_cast<quintptr>(
                    native->nativeResourceForScreen("dri_crtcid", window->screen())));
                rkrobot::DrmWriteback wb(fd, crtc, QString::fromLocal8Bit(argv[1]));
                wb.capture();
                wb.publish();
                std::cout << QJsonDocument(wb.report()).toJson().constData();
                passed = true;
            }
            catch (const std::exception& e)
            {
                std::cerr << e.what() << '\n';
            }
            QMetaObject::invokeMethod(&app, "quit", Qt::QueuedConnection);
        },
        Qt::DirectConnection);
    QTimer::singleShot(500, window, &QQuickWindow::update);
    QTimer::singleShot(10000, &app, &QCoreApplication::quit);
    app.exec();
    return passed ? 0 : 1;
}
