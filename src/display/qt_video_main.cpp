#include "thread_policy.hpp"
#include "qt_video_session.hpp"
#include "app_release_lease.hpp"
#include <optional>
#include "qt_interaction_controller.hpp"
#include "qt_preferences.hpp"
#include <QCommandLineParser>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QSaveFile>
#include <QJsonDocument>
#include <QTextStream>
#include <QDir>
#include <unistd.h>
#include <gst/gst.h>
#include <csignal>

namespace
{
volatile std::sig_atomic_t shutdown_requested = 0;

void request_shutdown(int)
{
    shutdown_requested = 1;
}

bool write_report(const QString& path, const QJsonObject& report)
{
    if (path.isEmpty())
    {
        return true;
    }
    QSaveFile file(path);
    const auto data = QJsonDocument(report).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    if (qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "drm"
        || qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "auto")
    {
        format.setAlphaBufferSize(8);
    }
    QSurfaceFormat::setDefaultFormat(format);
    rkrobot::threads::apply(rkrobot::threads::Role::Ui);
    QGuiApplication app(argc, argv);
    // EGLFS installs its own signal handlers while creating the application.
    // Register afterwards so service shutdown runs the normal cleanup path.
    if (std::signal(SIGINT, request_shutdown) == SIG_ERR
        || std::signal(SIGTERM, request_shutdown) == SIG_ERR)
    {
        return 2;
    }
    QTimer signal_timer;
    QObject::connect(&signal_timer,
                     &QTimer::timeout,
                     &app,
                     []
                     {
                         if (shutdown_requested)
                         {
                             QCoreApplication::quit();
                         }
                     });
    signal_timer.start(100);
    QCoreApplication::setApplicationName("rk3576-video-ui");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Qt GPU preview and shared recording; microphone starts only on explicit recording");
    parser.addHelpOption();
    parser.addOption(
        {"source", "Fixed source: test, camera (/dev/video51), or network", "source", "test"});
    parser.addOption({"stream-url", "SRT H.265/AAC input URL for network source", "url"});
    parser.addOption(
        {"camera-profile", "Camera mode: 720p, 1080p, 4k, 1080p60, 4k30 or 4k60", "profile", "1080p60"});
    const QDir executable_directory(QCoreApplication::applicationDirPath());
    const QDir project(executable_directory.absoluteFilePath(
        executable_directory.dirName() == "bin" ? ".." : "../.."));
    std::optional<rkrobot::AppReleaseLease> release_lease;
    try
    {
        release_lease.emplace(project.absolutePath().toStdString());
    }
    catch (const std::exception& error)
    {
        QTextStream(stderr) << "Application release unavailable: " << error.what() << '\n';
        return 3;
    }

    parser.addOption({"config",
                      "Private absolute preferences file",
                      "path",
                      QDir(QCoreApplication::applicationDirPath())
                          .absoluteFilePath("../qt-settings/preferences.json")});
    parser.addOption({"no-config", "Ignore saved preferences and disable saving"});
    parser.addOption({"frequency-guard", "Opt in to bounded policy4 frequency leases"});
    parser.addOption({"auto-start", "Start preview when the window opens"});
    parser.addOption(
        {"seconds", "Exit after 1..3600 seconds; 0 means interactive", "seconds", "0"});
    parser.addOption({"report", "Write a JSON statistics report on exit", "path"});
    parser.addOption({"check", "Check runtime plugins without opening a media source"});
    parser.addOption({"test-snapshot", "Save this Qt window as PNG (test source only)", "path"});
    parser.addOption(
        {"record-audio", "Recording audio: microphone or silence", "mode", "microphone"});
    parser.addOption({"record-dir", "Private absolute directory for MP4 recordings", "path"});
    parser.addOption(
        {"record-budget-mib", "Managed recording budget in MiB (64..1048576)", "MiB", "2048"});
    parser.addOption(
        {"detect-model",
         "Absolute YOLO26 RK3576 model path",
         "path",
         QDir(QCoreApplication::applicationDirPath())
             .absoluteFilePath("../../models/yolo26n-rk3576-mixed-512-head/model.rknn")});
    parser.addOption(
        {"snapshot-dir", "Private absolute directory for source JPEG snapshots", "path"});
    parser.addOption({"event-log",
                      "Absolute SQLite event metadata path",
                      "path",
                      QDir(QCoreApplication::applicationDirPath())
                          .absoluteFilePath("../qt-events/events.sqlite")});
    parser.addOption({"task-journal",
                      "Private persistent task journal",
                      "path",
                      QDir(QCoreApplication::applicationDirPath())
                          .absoluteFilePath("../qt-tasks/tasks.sqlite")});
    parser.addOption({"dds-key-file", "Enable authenticated DDS on this GUI task owner", "path"});
    parser.addOption({"dds-address", "Explicit local DDS IPv4 interface", "address", "127.0.0.1"});
    parser.addOption({"dds-peer", "Explicit DDS peer IPv4 address", "address", "127.0.0.1"});
    parser.addOption({"dds-service", "DDS service namespace", "name", "qt-media"});
    parser.addOption({"auto-snapshot", "Capture one source JPEG after preview starts"});
    parser.addOption({"auto-event-recording", "Enable silent event recording in the qualified 1080p60 mode"});
    parser.addOption({"auto-detect", "Enable NPU detection after preview starts"});
    parser.addOption({"detect-cores", "NPU cores: core0, core1, dual or split", "cores", "dual"});
    parser.addOption({"detect-preprocess", "Camera preprocessing: auto, rga or software", "mode", "auto"});
    parser.process(app);

    bool valid_seconds = false;
    const int seconds = parser.value("seconds").toInt(&valid_seconds);
    auto initial = parser.isSet("no-config") ? rkrobot::PreferenceLoad{}
                                             : rkrobot::load_preferences(parser.value("config"));
    if (parser.isSet("camera-profile"))
    {
        initial.values.camera_profile = parser.value("camera-profile");
    }
    if (parser.isSet("source"))
    {
        initial.values.source = parser.value("source");
        if (initial.values.source != "network")
        {
            initial.values.input_url.clear();
        }
    }
    if (parser.isSet("stream-url"))
    {
        initial.values.input_url = parser.value("stream-url");
    }
    const auto source = initial.values.source;
    if (!rkrobot::validate_preferences(initial.values))
    {
        QTextStream(stderr) << "Invalid input preferences or explicit source URL\n";
        return 2;
    }
    if (!valid_seconds || seconds < 0 || seconds > 3600
        || (source != "test" && source != "camera" && source != "network")
        || (parser.isSet("test-snapshot") && source != "test")
        || (parser.value("record-audio") != "microphone"
            && parser.value("record-audio") != "silence"))
    {
        QTextStream(stderr) << "Invalid --source or --seconds\n";
        return 2;
    }
    if ((parser.value("detect-cores") != "core0" && parser.value("detect-cores") != "core1"
         && parser.value("detect-cores") != "dual" && parser.value("detect-cores") != "split")
        || (parser.value("detect-preprocess") != "auto"
            && parser.value("detect-preprocess") != "rga"
            && parser.value("detect-preprocess") != "software"))
    {
        QTextStream(stderr) << "Invalid detection configuration\n";
        return 2;
    }
    bool budget_valid = false;
    const auto budget_mib = parser.value("record-budget-mib").toULongLong(&budget_valid);
    if (!budget_valid || budget_mib < 64 || budget_mib > 1048576)
    {
        QTextStream(stderr) << "record-budget-mib must be 64..1048576\n";
        return 2;
    }
    gst_init(nullptr, nullptr);
    int result = 0;
    {
        rkrobot::QtVideoSession session(source);
        try
        {
            session.configure_camera_profile(initial.values.camera_profile);
            if (source == "network")
            {
                session.configure_network(initial.values.input_url);
            }
            else if (parser.isSet("stream-url"))
            {
                throw std::invalid_argument("stream-url requires network source");
            }
        }
        catch (const std::exception&)
        {
            QTextStream(stderr) << "Invalid source or camera profile configuration\n";
            return 2;
        }
        session.configure_preferences(parser.value("config"), initial, !parser.isSet("no-config"));
        session.configure_recording(parser.value("record-dir"),
                                    parser.value("record-audio") == "microphone",
                                    budget_mib * 1024 * 1024);
        session.configure_detection(parser.value("detect-model"),
                                    parser.value("detect-cores"),
                                    parser.value("detect-preprocess"));
        session.configure_snapshot(parser.value("snapshot-dir"));
        session.configure_task_journal(parser.value("task-journal"));
        if (parser.isSet("frequency-guard"))
        {
            session.enable_frequency_guard();
        }
        if (parser.isSet("dds-key-file"))
        {
            session.configure_task_dds(parser.value("dds-key-file"),
                                       parser.value("dds-address"),
                                       parser.value("dds-peer"),
                                       parser.value("dds-service"));
        }
        bool snapshot_started = false;
        bool detection_started = false;
        QObject::connect(
            &session,
            &rkrobot::QtVideoSession::changed,
            &app,
            [&]
            {
                if (parser.isSet("auto-snapshot") && !snapshot_started
                    && session.phase() == "Playing")
                {
                    snapshot_started = true;
                    QTimer::singleShot(1000,
                                       &session,
                                       [&session]
                                       {
                                           auto* interaction =
                                               qobject_cast<rkrobot::QtInteractionController*>(
                                                   session.interaction());
                                           interaction->request("Snapshot");
                                       });
                }
                if (parser.isSet("auto-detect") && !detection_started
                    && session.phase() == "Playing")
                {
                    detection_started = true;
                    QTimer::singleShot(0, &session, [&session] {
                        session.toggleDetection();
                        // Opt-in laboratory comparison only. Normal runs keep pressure feedback.
                        if (qEnvironmentVariableIsSet("RKROBOT_A2_FIXED_RATE"))
                            session.set_fixed_detection_rate(30);
                    });
                }
            });
        QString error;
        if (!session.check_dependencies(error))
        {
            QTextStream(stderr) << error << '\n';
            return 1;
        }
        if (parser.isSet("check"))
        {
            QTextStream(stdout) << "Qt " << qVersion() << "; qmlglsink/GL/source plugins ready\n";
            return 0;
        }
        session.configure_event_log(parser.value("event-log"));
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl(QStringLiteral("qrc:/qt_video.qml")));
        if (engine.rootObjects().isEmpty())
        {
            return 1;
        }
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        auto* item = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
        if (!window || !item)
        {
            QTextStream(stderr) << "Qt video surface missing\n";
            return 1;
        }
        session.attach(window, item);
        if (parser.isSet("auto-event-recording"))
            QTimer::singleShot(5000, &session, &rkrobot::QtVideoSession::toggleEventRecording);
        if (parser.isSet("test-snapshot"))
        {
            const auto path = parser.value("test-snapshot");
            QTimer::singleShot(3000,
                               window,
                               [window, path]
                               {
                                   if (!window->grabWindow().save(path))
                                   {
                                       QCoreApplication::exit(1);
                                   }
                               });
        }
        QObject::connect(
            &app, &QCoreApplication::aboutToQuit, &session, &rkrobot::QtVideoSession::shutdown);
        if (seconds > 0)
        {
            QObject::connect(&session,
                             &rkrobot::QtVideoSession::failed,
                             &app,
                             []
                             {
                                 QCoreApplication::exit(1);
                             });
            QTimer::singleShot(seconds * 1000, &app, &QCoreApplication::quit);
        }
        if (parser.isSet("auto-start"))
        {
            QTimer::singleShot(
                session.direct_display() ? 750 : 0, &session, &rkrobot::QtVideoSession::start);
        }
        result = app.exec();
        session.shutdown();
        auto report = session.report();
        if (auto* status = window->findChild<QObject*>("mediaStatus"))
        {
            report.insert("ui_media_status", status->property("text").toString());
        }
        auto* viewport = window->findChild<QObject*>("renderViewport");
        if (viewport)
        {
            report.insert("qt_shader_status", viewport->property("shaderStatus").toInt());
            report.insert("qt_shader_log", viewport->property("shaderLog").toString());
        }
        // Shader status alone is not pixel validation; the dedicated GPU test
        // checks actual colored/grayscale output on this board.
        QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
        if (!write_report(parser.value("report"), report)
            || (seconds > 0 && !report.value("passed").toBool()))
        {
            result = 1;
        }
    }
    gst_deinit();
    return result;
}
