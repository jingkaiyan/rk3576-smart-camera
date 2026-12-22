#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QQuickItem>
#include <cmath>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>
#include <QSurfaceFormat>
#include <algorithm>
#include <iostream>

namespace
{
QQuickItem* visual_item(QQuickItem* parent, const QString& name)
{
    if (parent->objectName() == name)
        return parent;
    for (auto* child : parent->childItems())
        if (auto* found = visual_item(child, name))
            return found;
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
    QQmlApplicationEngine engine;
    // Synthetic geometry only: no camera, microphone or NPU model.
    engine.loadData(R"(
import QtQuick 2.15
import QtQuick.Window 2.15
Window {
    visible: true; visibility: Window.FullScreen
    width: 1024; height: 600; color: "#070e15"
    property int angle: 0
    property bool mirror: false
    property real sampleAspect: 16 / 9
    property rect selected: Qt.rect(0, 0, 0, 0)
    Item {
        anchors.centerIn: parent
        width: angle % 180 === 0 ? parent.width : parent.height
        height: angle % 180 === 0 ? parent.height : parent.width
        rotation: angle
        DetectionOverlay {
            id: overlay; objectName: "overlay"; anchors.fill: parent
            selecting: true
            pictureRect: sampleAspect > 1.5 ? Qt.rect(0, 0, 0, 0) :
                Qt.rect((width - fittedWidth) / 2 + 3, (height - fittedHeight) / 2 + 2,
                        fittedWidth, fittedHeight)
            onRegionSelected: function(x, y, w, h) { selected = Qt.rect(x, y, w, h) }
            aspectRatio: sampleAspect
            transform: Scale { origin.x: overlay.width / 2; xScale: mirror ? -1 : 1 }
            region: ({enabled:true, occupied:true, phase:"Occupied", x:.1, y:.1, w:.7, h:.65})
            boxes: [{x: 0.2, y: 0.25, w: 0.25, h: 0.35, score: 0.9, label: "synthetic test"},
                    {x:.8, y:.7, w:.08, h:.08, motion:true, label:"motion debug"}]
        }
    }
})",
                    QUrl("qrc:/overlay-test.qml"));
    if (engine.rootObjects().isEmpty())
    {
        return 1;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!window)
    {
        return 1;
    }
    auto* overlay = window->findChild<QQuickItem*>("overlay");
    if (!overlay)
    {
        return 1;
    }
    int stage = 0;
    bool passed = true;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            if (stage == 0)
            {
                auto* overlay = window->findChild<QQuickItem*>("overlay");
                auto* motion = visual_item(window->contentItem(), "motionRegionBox");
                auto* person = visual_item(window->contentItem(), "personDetectionBox");
                if (!overlay || !motion || !person || motion->isVisible() || !person->isVisible())
                {
                    std::cerr << "Default home-camera overlay visibility failed: overlay=" << bool(overlay)
                              << " motion=" << bool(motion) << " person=" << bool(person)
                              << " motion-visible=" << (motion && motion->isVisible())
                              << " person-visible=" << (person && person->isVisible()) << "\n";
                    app.exit(1);
                    return;
                }
                overlay->setProperty("showMotionDebug", true);
                QCoreApplication::processEvents();
                if (!motion->isVisible() || !person->isVisible())
                {
                    std::cerr << "Motion debug toggle failed\n";
                    app.exit(1);
                    return;
                }
                overlay->setProperty("showMotionDebug", false);
            }
            const auto image = window->grabWindow();
            const int angle = ((stage % 8) / 2) * 90;
            const bool mirror = stage % 2;
            const double width = angle % 180 ? window->height() : window->width();
            const double height = angle % 180 ? window->width() : window->height();
            const double aspect = stage < 8 ? 16.0 / 9 : 4.0 / 3;
            const double cw = std::min(width, height * aspect);
            const double ch = cw / aspect;
            const double left = (width - cw) / 2 + (stage < 8 ? 0 : 3);
            const double top = (height - ch) / 2 + (stage < 8 ? 0 : 2);
            double x = left + .2 * cw + 1 - width / 2;
            double y = top + .425 * ch - height / 2;
            if (mirror)
            {
                x = -x;
            }
            double sx = x, sy = y;
            if (angle == 90)
            {
                sx = -y;
                sy = x;
            }
            if (angle == 180)
            {
                sx = -x;
                sy = -y;
            }
            if (angle == 270)
            {
                sx = y;
                sy = -x;
            }
            const int px = qRound((window->width() / 2.0 + sx) * image.devicePixelRatio());
            const int py = qRound((window->height() / 2.0 + sy) * image.devicePixelRatio());
            bool edge = false;
            for (int dy = -2; dy <= 2; ++dy)
            {
                for (int dx = -2; dx <= 2; ++dx)
                {
                    if (!image.rect().contains(px + dx, py + dy))
                    {
                        continue;
                    }
                    const auto color = image.pixelColor(px + dx, py + dy);
                    edge = edge || (color.green() > 210 && color.red() > 100 && color.red() < 180);
                }
            }
            double rx = left + .1 * cw + 1 - width / 2;
            double ry = top + .55 * ch - height / 2;
            if (mirror)
            {
                rx = -rx;
            }
            double tx = rx, ty = ry;
            if (angle == 90)
            {
                tx = -ry;
                ty = rx;
            }
            if (angle == 180)
            {
                tx = -rx;
                ty = -ry;
            }
            if (angle == 270)
            {
                tx = ry;
                ty = -rx;
            }
            const int rpx = qRound((window->width() / 2.0 + tx) * image.devicePixelRatio());
            const int rpy = qRound((window->height() / 2.0 + ty) * image.devicePixelRatio());
            bool region_edge = false;
            for (int dy = -2; dy <= 2; ++dy)
            {
                for (int dx = -2; dx <= 2; ++dx)
                {
                    if (!image.rect().contains(rpx + dx, rpy + dy))
                    {
                        continue;
                    }
                    const auto color = image.pixelColor(rpx + dx, rpy + dy);
                    region_edge = region_edge
                                  || (color.red() > 235 && color.green() > 150
                                      && color.green() < 205 && color.blue() < 130);
                }
            }
            window->setProperty("selected", QRectF());
            const auto from = overlay->mapToScene({left + .8 * cw, top + .72 * ch});
            const auto to = overlay->mapToScene({left + .15 * cw, top + .2 * ch});
            QMouseEvent press(QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton,
                              Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton,
                                Qt::NoModifier);
            QCoreApplication::sendEvent(window, &press);
            QCoreApplication::sendEvent(window, &release);
            const auto selected = window->property("selected").toRectF();
            const bool drag = std::abs(selected.x() - .15) < .005
                              && std::abs(selected.y() - .2) < .005
                              && std::abs(selected.width() - .65) < .005
                              && std::abs(selected.height() - .52) < .005;
            if (!drag)
            {
                std::cerr << "ROI drag failed stage " << stage << '\n';
            }
            passed = passed && !image.isNull() && edge && region_edge && drag;
            if (++stage == 16)
            {
                std::cout << "Overlay rendering and ROI drag with fitted/explicit geometry: 16, passed=" << passed
                          << '\n';
                app.exit(passed ? 0 : 1);
                return;
            }
            window->setProperty("angle", ((stage % 8) / 2) * 90);
            window->setProperty("sampleAspect", stage < 8 ? 16.0 / 9 : 4.0 / 3);
            window->setProperty("mirror", bool(stage % 2));
        });
    timer.start(250);
    QTimer::singleShot(10000,
                       &app,
                       [&]
                       {
                           app.exit(1);
                       });
    return app.exec();
}
