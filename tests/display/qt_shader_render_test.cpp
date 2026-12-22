#include "qt_video_session.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <algorithm>

namespace
{
double mean_chroma(const QImage& frame, const QRect& area)
{
    double total = 0;
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        for (int x = area.left(); x <= area.right(); ++x)
        {
            const auto pixel = frame.pixelColor(x, y);
            total += std::max({pixel.red(), pixel.green(), pixel.blue()})
                     - std::min({pixel.red(), pixel.green(), pixel.blue()});
        }
    }
    return total / static_cast<double>(area.width() * area.height());
}

QRect sample_area(const QImage& image, QQuickItem* viewport, double left, double right)
{
    const auto origin = viewport->mapToScene(QPointF(0, 0));
    const double ratio = image.devicePixelRatio();
    return QRectF((origin.x() + viewport->width() * left) * ratio,
                  (origin.y() + viewport->height() * 0.25) * ratio,
                  viewport->width() * (right - left) * ratio,
                  viewport->height() * 0.35 * ratio)
        .toAlignedRect()
        .intersected(image.rect());
}

double mean_level(const QImage& frame, const QRect& area)
{
    double total = 0;
    for (int y = area.top(); y <= area.bottom(); ++y)
    {
        for (int x = area.left(); x <= area.right(); ++x)
        {
            const auto pixel = frame.pixelColor(x, y);
            total += (pixel.red() + pixel.green() + pixel.blue()) / 3.0;
        }
    }
    return total / static_cast<double>(area.width() * area.height());
}
} // namespace

int main(int argc, char* argv[])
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
    const QDir output(QString::fromLocal8Bit(argv[1]));
    if (!output.exists())
    {
        return 2;
    }
    gst_init(nullptr, nullptr);
    // Only synthetic input is supported: never capture camera images here.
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
    auto* viewport = window ? window->findChild<QQuickItem*>("renderViewport") : nullptr;
    auto* controls = window ? window->findChild<QObject*>("renderControls") : nullptr;
    if (!surface || !viewport || !controls)
    {
        return 1;
    }
    window->showNormal();
    window->resize(1024, 600);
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
    qulonglong next_frame = 20;
    QJsonObject report;
    bool snapshots_saved = true;
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            if (elapsed.elapsed() > 15000)
            {
                report.insert("error", viewport->property("shaderLog").toString());
                QCoreApplication::exit(1);
                return;
            }
            if (session.rendered_frames() < next_frame)
            {
                return;
            }
            const auto frame = window->grabWindow();
            if (frame.isNull())
            {
                QCoreApplication::exit(1);
                return;
            }
            if (stage == 0)
            {
                report.insert("original_chroma",
                              mean_chroma(frame, sample_area(frame, viewport, 0.2, 0.8)));
                report.insert("original_level",
                              mean_level(frame, sample_area(frame, viewport, 0.2, 0.8)));
                snapshots_saved &= frame.save(output.filePath("workbench-original.png"));
                controls->setProperty("saturation", 0.0);
                ++stage;
            }
            else if (stage == 1)
            {
                report.insert("monochrome_chroma",
                              mean_chroma(frame, sample_area(frame, viewport, 0.2, 0.8)));
                snapshots_saved &= frame.save(output.filePath("workbench-monochrome.png"));
                controls->setProperty("mode", 2);
                ++stage;
            }
            else if (stage == 2)
            {
                report.insert("split_original_chroma",
                              mean_chroma(frame, sample_area(frame, viewport, 0.2, 0.4)));
                report.insert("split_processed_chroma",
                              mean_chroma(frame, sample_area(frame, viewport, 0.6, 0.8)));
                snapshots_saved &= frame.save(output.filePath("workbench-compare.png"));
                controls->setProperty("mode", 1);
                controls->setProperty("saturation", 1.0);
                controls->setProperty("brightness", 0.15);
                ++stage;
            }
            else if (stage == 3)
            {
                report.insert("bright_level",
                              mean_level(frame, sample_area(frame, viewport, 0.2, 0.8)));
                controls->setProperty("brightness", 0.0);
                ++stage;
            }
            else
            {
                report.insert("reset_level",
                              mean_level(frame, sample_area(frame, viewport, 0.2, 0.8)));
                ++stage;
                QCoreApplication::quit();
            }
            next_frame = session.rendered_frames() + 8;
        });
    timer.start(100);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const int result = app.exec();
    session.stop();
    const bool passed =
        result == 0 && stage == 5 && snapshots_saved
        && report.value("original_chroma").toDouble() > 30
        && report.value("monochrome_chroma").toDouble() < 3
        && report.value("split_original_chroma").toDouble() > 30
        && report.value("split_processed_chroma").toDouble() < 3
        && report.value("bright_level").toDouble() > report.value("original_level").toDouble() + 8
        && std::abs(report.value("reset_level").toDouble()
                    - report.value("original_level").toDouble())
               < 1;
    report.insert("passed", passed);
    report.insert("shader_status", viewport->property("shaderStatus").toInt());
    report.insert("shader_log", viewport->property("shaderLog").toString());
    report.insert("shader_compiled", viewport->property("shaderCompiled").toBool());
    report.insert("validation",
                  "actual pixels; Qt status is recorded without being used as a gate");
    report.insert("source", "synthetic SMPTE only");
    report.insert("renderer", session.report().value("gl_renderer"));
    QSaveFile file(output.filePath("shader-pixel-result.json"));
    if (!file.open(QIODevice::WriteOnly))
    {
        return 1;
    }
    const auto data = QJsonDocument(report).toJson();
    if (file.write(data) != data.size() || !file.commit())
    {
        return 1;
    }
    QTextStream(stdout) << data;
    return passed ? 0 : 1;
}
