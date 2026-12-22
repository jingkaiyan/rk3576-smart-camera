#include "qt_video_session.hpp"
#include "qt_display_geometry.hpp"
#include "third_party/qt-qpa-5.15.13/qplatformnativeinterface.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFile>
#include <QDir>
#include <QElapsedTimer>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <cstring>
#include <gst/gst.h>
#include <iostream>

uint64_t plane_property(int fd, uint32_t plane, const char* name)
{
    uint64_t value = UINT64_MAX;
    auto* props = drmModeObjectGetProperties(fd, plane, DRM_MODE_OBJECT_PLANE);
    if (!props)
    {
        return value;
    }
    for (uint32_t i = 0; i < props->count_props; ++i)
    {
        auto* p = drmModeGetProperty(fd, props->props[i]);
        if (p && std::strcmp(p->name, name) == 0)
        {
            value = props->prop_values[i];
        }
        if (p)
        {
            drmModeFreeProperty(p);
        }
    }
    drmModeFreeObjectProperties(props);
    return value;
}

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
    rkrobot::QtVideoSession session("camera");
    session.configure_camera_profile(argc == 4 ? argv[3] : "4k30");
    QDir output(QString::fromLocal8Bit(argv[1]));
    if (!output.exists() || !session.direct_display())
    {
        return 2;
    }
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(argc >= 3 && argv[2][0] ? QUrl::fromLocalFile(QString::fromLocal8Bit(argv[2]))
                          : QUrl("qrc:/qt_video.qml"));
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
    auto* viewport = window->findChild<QQuickItem*>("renderViewport");
    auto* card = viewport->parentItem();
    const auto original_x = card->x();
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
    int stage = 0;
    bool pending = false;
    QJsonArray rows;
    QElapsedTimer settle;
    settle.start();
    QSharedPointer<QQuickItemGrabResult> grab;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            if (pending || session.phase() != "Playing" || session.rendered_frames() < 10
                || settle.elapsed() < 1000)
            {
                return;
            }
            pending = true;
            grab = window->contentItem()->grabToImage();
            if (!grab)
            {
                QCoreApplication::exit(1);
                return;
            }
            QObject::connect(
                grab.data(),
                &QQuickItemGrabResult::ready,
                &app,
                [&]
                {
                    const auto image = grab->image();
                    const auto logical = session.display_rect();
                    const auto geometry = rkrobot::camera_display_geometry(
                        surface->mapRectToScene({0, 0, surface->width(), surface->height()}),
                        QSizeF(window->size()),
                        window->devicePixelRatio());
                    auto* native = QGuiApplication::platformNativeInterface();
                    const int fd = static_cast<int>(
                        reinterpret_cast<qintptr>(native->nativeResourceForIntegration("dri_fd")));
                    drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1);
                    const auto plane =
                        session.report().value("drm_preview").toObject().value("plane").toInt();
                    const auto p = geometry.pixels;
                    const bool plane_matches =
                        plane_property(fd, plane, "CRTC_X") == uint64_t(p.x())
                        && plane_property(fd, plane, "CRTC_Y") == uint64_t(p.y())
                        && plane_property(fd, plane, "CRTC_W") == uint64_t(p.width())
                        && plane_property(fd, plane, "CRTC_H") == uint64_t(p.height());
                    const auto alpha = [&](qreal x, qreal y)
                    {
                        const int px = qBound(
                            0, qRound(x * image.width() / window->width()), image.width() - 1);
                        const int py = qBound(
                            0, qRound(y * image.height() / window->height()), image.height() - 1);
                        return image.pixelColor(px, py).alpha();
                    };
                    const auto cx = logical.center().x(), cy = logical.center().y();
                    const int center = alpha(cx, cy), left = alpha(logical.left() - 3, cy),
                              right = alpha(logical.right() + 3, cy);
                    const bool mask_matches = center < 8 && left > 247 && right > 247;
                    const bool passed =
                        logical == geometry.logical && plane_matches && mask_matches;
                    image.save(output.filePath(QString("ui-%1.png").arg(stage)));
                    rows.append(QJsonObject{{"stage", stage},
                                            {"passed", passed},
                                            {"plane_matches", plane_matches},
                                            {"mask_matches", mask_matches},
                                            {"alpha_center", center},
                                            {"alpha_left", left},
                                            {"alpha_right", right},
                                            {"x", p.x()},
                                            {"y", p.y()},
                                            {"w", p.width()},
                                            {"h", p.height()}});
                    ++stage;
                    if (stage == 1)
                    {
                        card->setX(original_x + 24);
                    }
                    if (stage == 2)
                    {
                        card->setTransformOrigin(QQuickItem::TopLeft);
                        card->setScale(.8);
                    }
                    if (stage == 3)
                    {
                        QCoreApplication::quit();
                    }
                    settle.restart();
                    pending = false;
                });
        });
    timer.start(100);
    QTimer::singleShot(750, &session, &rkrobot::QtVideoSession::start);
    QTimer::singleShot(20000,
                       &app,
                       []
                       {
                           QCoreApplication::exit(1);
                       });
    const int result = app.exec();
    session.shutdown();
    bool passed = result == 0 && rows.size() == 3;
    for (const auto& r : rows)
    {
        passed = passed && r.toObject().value("passed").toBool();
    }
    QJsonObject report{{"passed", passed}, {"cases", rows}, {"session", session.report()}};
    QFile file(output.filePath("result.json"));
    if (!file.open(QIODevice::WriteOnly))
    {
        return 1;
    }
    file.write(QJsonDocument(report).toJson());
    std::cout << QJsonDocument(report).toJson(QJsonDocument::Compact).constData() << '\n';
    return passed ? 0 : 1;
}
