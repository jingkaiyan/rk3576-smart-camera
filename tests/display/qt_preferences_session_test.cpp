#include "qt_video_session.hpp"
#include "qt_preferences.hpp"
#include <QGuiApplication>
#include <QJsonDocument>
#include <QFileInfo>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <stdexcept>

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

int main(int argc, char* argv[])
{
    if (argc != 2 && argc != 3)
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
    const auto loaded = rkrobot::load_preferences(QString::fromLocal8Bit(argv[1]));
    require(loaded.status == "Loaded", "Restart fixture unavailable");
    rkrobot::QtVideoSession session(loaded.values.source);
    if (loaded.values.source == "network")
    {
        session.configure_network(loaded.values.input_url);
    }
    session.configure_preferences(QString::fromLocal8Bit(argv[1]), loaded, true);
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML failed to load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface missing");
    session.attach(window, surface);
    window->setVisibility(QWindow::Windowed);
    window->resize(1024, 600);
    auto* panel = window->findChild<QQuickItem*>("publishPanel");
    require(panel, "Publish panel missing");
    panel->setVisible(true);
    QString error;
    bool complete = false;
    QTimer::singleShot(
        1500,
        &app,
        [&]
        {
            try
            {
                require(session.phase() == "Idle" && session.source() == loaded.values.source,
                        "Restoring preferences started input");
                require(session.rotation() == 270 && session.mirrored(),
                        "Display settings missing");
                require(session.roi().value("x").toDouble() == .25
                            && !session.roi().value("enabled").toBool(),
                        "ROI settings/flags incorrect");
                const auto report = session.report();
                require(session.camera_profile_name() == loaded.values.camera_profile,
                        "Saved camera profile did not restore into session");
                require(report.value("source_instances").toInt() == 0
                            && report.value("received_frames").toInt() == 0,
                        "Restoring preferences opened a media source");
                require(!session.publisher()->property("active").toBool()
                            && !session.roi_capture()->property("enabled").toBool(),
                        "Restoring preferences activated a task");
                auto* publish = window->findChild<QQuickItem*>("publishPanel");
                auto* address = window->findChild<QObject*>("publishAddress");
                require(publish && address && publish->property("bitrate").toInt() == 4000000
                            && publish->property("gop").toInt() == 60
                            && address->property("text").toString() == loaded.values.publish_url,
                        "Publish form did not restore");
                require(publish->y() + publish->height() <= window->height(),
                        "Publish panel extends beyond small screen");
                if (loaded.values.source == "network")
                {
                    require(session.input()->property("endpoint").toString()
                                == loaded.values.input_url,
                            "Network input URL was not restored");
                }
                if (argc == 3)
                {
                    require(window->grabWindow().save(QString::fromLocal8Bit(argv[2])),
                            "Synthetic UI screenshot failed");
                }
                if (session.source() == "camera")
                {
                    const auto next = session.camera_profile_name() == "4k" ? "1080p" : "4k";
                    require(session.selectCameraProfile(next), "Idle selection before save failed");
                }
                require(session.savePreferences(
                            loaded.values.publish_url, loaded.values.bitrate, loaded.values.gop),
                        "Session did not submit current settings for saving");
                complete = true;
            }
            catch (const std::exception& failure)
            {
                error = QString::fromUtf8(failure.what());
            }
            app.quit();
        });
    app.exec();
    session.shutdown();
    const auto saved = rkrobot::load_preferences(QString::fromLocal8Bit(argv[1]));
    if (saved.status != "Loaded" || saved.schema != 2
        || saved.values.camera_profile != session.camera_profile_name())
    {
        complete = false;
        error = "Selected camera profile did not reach the committed file";
    }
    auto report = session.report();
    report.insert("preferences_restart_completed", complete);
    report.insert("preferences_restart_error", error);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return complete ? 0 : 1;
}
