#include "qt_video_session.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopedValueRollback>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QThread>
#include <atomic>
#include <gst/gst.h>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

} // namespace

int main(int argc, char** argv)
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
    const QString folder = QString::fromLocal8Bit(argv[1]);
    const QString endpoint = argc == 3 ? QString::fromLocal8Bit(argv[2]) : QString{};
    require(QDir().mkpath(folder) && chmod(folder.toLocal8Bit().constData(), 0700) == 0,
            "Fixture directory unavailable");
    std::atomic<unsigned> memory_mib{2048};
    std::atomic<bool> stall_once{false};
    rkrobot::QtVideoSession session("test");
    session.configure_resource_reader(
        [&]
        {
            if (stall_once.exchange(false))
            {
                std::this_thread::sleep_for(std::chrono::seconds(4));
            }
            return rkrobot::ResourceSample{true,
                                           4096ull * 1048576,
                                           std::uint64_t(memory_mib.load()) * 1048576,
                                           256ull * 1048576,
                                           10.0,
                                           40000};
        });
    session.configure_recording(folder + "/recordings", false);
    session.configure_snapshot(folder + "/snapshots");
    session.configure_task_journal(folder + "/private/tasks.sqlite");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML did not load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface unavailable");
    session.attach(window, surface);

    auto resources = [&]
    {
        return session.task_report().value("resources").toObject();
    };
    auto latest = [&]
    {
        return session.task_report().value("latest").toObject().value("recording").toObject();
    };
    auto dispatch = [&](QJsonObject command, QString id = "query")
    {
        command.insert("schema_version", 1);
        command.insert("caller_instance_id", "qt");
        command.insert("request_id", id);
        return QJsonDocument::fromJson(
                   QByteArray::fromStdString(session.task_dispatch(
                       QJsonDocument(command).toJson(QJsonDocument::Compact).toStdString(),
                       session.task_report().value("runtime_epoch").toString().toStdString())))
            .object();
    };
    auto start_command = [&](const char* kind)
    {
        return QJsonObject{
            {"command_type", "start"},
            {"ttl_ms", QString(kind) == "snapshot" ? 5000 : 0},
            {"arguments",
             QJsonObject{
                 {"action", kind},
                 {"configuration_token",
                  session.task_report().value("configuration_tokens").toObject().value(kind)}}}};
    };
    auto get_record = [&]
    {
        return dispatch({{"command_type", "get"},
                         {"task_id", latest().value("task_id")},
                         {"runtime_epoch", latest().value("task_epoch")}});
    };
    QElapsedTimer elapsed, checkpoint;
    elapsed.start();
    unsigned stage = 0;
    bool inside = false, passed = false;
    QString failure;
    qulonglong baseline = 0;
    qulonglong publishing_baseline = 0;
    unsigned responsive_ticks = 0;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            if (inside)
            {
                return;
            }
            QScopedValueRollback<bool> guard(inside, true);
            ++responsive_ticks;
            try
            {
                require(elapsed.elapsed() < 40000, "Resource fixture deadline exceeded");
                require(session.phase() != "Error", "Preview failed");
                require(!session.task_report().value("faulted").toBool(), "Journal failed");
                const auto policy = resources();
                if (stage == 0 && policy.value("admit_new").toBool() && session.phase() == "Playing"
                    && session.rendered_frames() > 10)
                {
                    require(
                        session.submit_media_task(rkrobot::TaskKind::Recording, {}, "record-once")
                            == "Accepted",
                        "Normal recording refused");
                    stage = 1;
                }
                else if (stage == 1 && latest().value("state") == "Running")
                {
                    if (!endpoint.isEmpty())
                    {
                        require(session.submit_media_task(rkrobot::TaskKind::Publishing,
                                                          {{"endpoint", endpoint},
                                                           {"bitrate", 1000000},
                                                           {"gop", 15},
                                                           {"microphone", false}},
                                                          "publish-once")
                                    == "Accepted",
                                "Normal publisher refused");
                    }
                    stage = 11;
                }
                else if (stage == 11
                         && (endpoint.isEmpty()
                             || session.publisher()->property("phase").toString() == "Publishing"))
                {
                    memory_mib = 400;
                    stage = 2;
                }
                else if (stage == 2 && policy.value("pressure") == "Constrained")
                {
                    require(session.submit_media_task(rkrobot::TaskKind::Snapshot, {}, "gui-denied")
                                == "Busy",
                            "GUI bypassed admission");
                    require(dispatch(start_command("snapshot"), "dds-denied").value("error")
                                == "Busy",
                            "Canonical protocol bypassed admission");
                    const auto replay = dispatch(start_command("recording"), "record-once");
                    require(replay.value("replay").toBool()
                                && replay.value("task_id") == latest().value("task_id"),
                            "Pressure rejected a known request replay");
                    require(get_record().value("ok").toBool(), "Pressure blocked get");
                    baseline = session.rendered_frames();
                    checkpoint.start();
                    publishing_baseline =
                        session.publisher()->property("videoBuffers").toULongLong();
                    stage = 3;
                }
                else if (stage == 3)
                {
                    if (checkpoint.elapsed() > 2300)
                    {
                        require(latest().value("state") == "Running"
                                    && session.rendered_frames() > baseline + 30,
                                "Pressure stopped recording or preview");
                        require(endpoint.isEmpty()
                                    || session.publisher()->property("videoBuffers").toULongLong()
                                           > publishing_baseline + 20,
                                "Pressure stalled the running publisher");
                        memory_mib = 128;
                        stage = 5;
                    }
                }
                else if (stage == 5 && policy.value("pressure") == "Critical")
                {
                    memory_mib = 2048;
                    stall_once = true;
                    baseline = session.rendered_frames();
                    stage = 6;
                }
                else if (stage == 6 && policy.value("pressure") == "Unavailable")
                {
                    require(policy.value("reason") == "StaleSample", "Wrong stale sensor reason");
                    require(get_record().value("state") == "Running"
                                && session.rendered_frames() > baseline + 20,
                            "Slow sensor blocked the GUI or recording");
                    require(session.stop_media_task(rkrobot::TaskKind::Recording) == "Accepted",
                            "Stale sensor blocked stop");
                    publishing_baseline =
                        session.publisher()->property("videoBuffers").toULongLong();
                    stage = 7;
                }
                else if (stage == 7 && latest().value("state") == "Completed"
                         && policy.value("pressure") == "Normal")
                {
                    require(policy.value("admit_new").toBool(),
                            "Recovery failed to restore normal budgets");
                    require(get_record().value("artifact").toString().endsWith(".mp4"),
                            "Stopped recording did not commit");
                    if (!endpoint.isEmpty())
                    {
                        require(session.publisher()->property("videoBuffers").toULongLong()
                                    > publishing_baseline + 20,
                                "Stopping recording stopped the publisher");
                        require(session.stop_media_task(rkrobot::TaskKind::Publishing)
                                    == "Accepted",
                                "Publisher stop refused after recovery");
                    }
                    require(session.submit_media_task(rkrobot::TaskKind::Snapshot, {}, "recovered")
                                == "Accepted",
                            "Recovered policy still refuses work");
                    stage = 8;
                }
                else if (stage == 8
                         && session.task_report()
                                    .value("latest")
                                    .toObject()
                                    .value("snapshot")
                                    .toObject()
                                    .value("state")
                                == "Completed"
                         && !session.publisher()->property("active").toBool())
                {
                    require(session.report().value("source_instances").toInt() == 1,
                            "Resource transitions reopened the video source");
                    passed = true;
                    app.quit();
                }
            }
            catch (const std::exception& error)
            {
                failure = QString::fromUtf8(error.what());
                app.exit(1);
            }
        });
    timer.start(50);
    QTimer::singleShot(0, &session, &rkrobot::QtVideoSession::start);
    const int result = app.exec();
    session.shutdown();
    auto report = session.report();
    report.insert("resource_test_passed", passed);
    report.insert("resource_test_stage", int(stage));
    report.insert("resource_test_error", failure);
    report.insert("responsive_ticks", int(responsive_ticks));
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && passed ? 0 : 1;
}
