#include "qt_interaction_controller.hpp"
#include "qt_recording_controller.hpp"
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
#include <QSurfaceFormat>
#include <QTextStream>
#include <QThread>
#include <gst/gst.h>
#include <stdexcept>
#include <sys/stat.h>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4)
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
    const bool long_run = argc == 4 && QString::fromLocal8Bit(argv[3]) == "--long";
    const QString folder = QString::fromLocal8Bit(argv[1]);
    const QString endpoint = QString::fromLocal8Bit(argv[2]);
    require(QDir().mkpath(folder) && chmod(folder.toLocal8Bit().constData(), 0700) == 0,
            "Private fixture directory unavailable");
    rkrobot::QtVideoSession session("test");
    session.configure_recording(folder + "/recordings", false);
    session.configure_snapshot(folder + "/snapshots");
    session.configure_task_journal(folder + "/private/tasks.sqlite");
    auto* interaction = qobject_cast<rkrobot::QtInteractionController*>(session.interaction());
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
    QElapsedTimer elapsed, checkpoint;
    elapsed.start();
    unsigned stage = 0;
    bool completed = false;
    QString failure;
    QJsonObject capture_task;
    qint64 publish_frames = 0;
    auto latest = [&](const char* kind)
    {
        return session.task_report().value("latest").toObject().value(kind).toObject();
    };
    auto dispatch = [&](QJsonObject command)
    {
        command.insert("schema_version", 1);
        command.insert("caller_instance_id", "qt");
        command.insert("request_id", "fixture-query");
        const auto epoch = session.task_report().value("runtime_epoch").toString();
        const auto bytes = QJsonDocument(command).toJson(QJsonDocument::Compact);
        return QJsonDocument::fromJson(QByteArray::fromStdString(session.task_dispatch(
                                           bytes.toStdString(), epoch.toStdString())))
            .object();
    };
    auto get = [&](const QJsonObject& task)
    {
        return dispatch({{"command_type", "get"},
                         {"task_id", task.value("task_id")},
                         {"runtime_epoch", task.value("task_epoch")}});
    };
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                require(elapsed.elapsed() < (long_run ? 75000 : 35000),
                        "Unified task fixture deadline exceeded");
                require(session.phase() != "Error", "Preview failed");
                require(!session.task_report().value("faulted").toBool(), "Task store failed");
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 8)
                {
                    const auto capture = [&] {
                        require(interaction->request("Snapshot", "ui", "ui-once") == "Accepted",
                                "Snapshot not accepted");
                        return latest("snapshot");
                    };
                    capture_task = capture();
                    const auto duplicate = capture();
                    require(duplicate.value("task_id") == capture_task.value("task_id"),
                            "UI retry created a second capture task");
                    stage = 1;
                    require(capture_task.value("task_id").toDouble() > 0,
                            "UI response lacks task identity");
                }
                else if (stage == 1 && latest("snapshot").value("state") == "Completed")
                {
                    const auto fetched = get(capture_task);
                    require(fetched.value("ok").toBool() && fetched.value("state") == "Completed",
                            "Cross-ingress query did not find the UI capture");
                    const auto token = session.task_report()
                                           .value("configuration_tokens")
                                           .toObject()
                                           .value("snapshot");
                    QJsonObject command{
                        {"command_type", "start"},
                        {"ttl_ms", 5000},
                        {"arguments",
                         QJsonObject{{"action", "snapshot"}, {"configuration_token", token}}}};
                    command.insert("schema_version", 1);
                    command.insert("caller_instance_id", "qt");
                    command.insert("request_id", capture_task.value("request_id"));
                    const auto replay =
                        QJsonDocument::fromJson(
                            QByteArray::fromStdString(session.task_dispatch(
                                QJsonDocument(command).toJson(QJsonDocument::Compact).toStdString(),
                                session.task_report()
                                    .value("runtime_epoch")
                                    .toString()
                                    .toStdString())))
                            .object();
                    require(replay.value("replay").toBool()
                                && replay.value("task_id") == capture_task.value("task_id"),
                            "UI capture replay created a second task");
                    require(session.report().value("snapshot").toObject().value("completed").toInt()
                                == 1,
                            "Replay started a second JPEG capture");
                    session.configure_snapshot(folder + "/snapshots");
                    require(interaction->request("Snapshot", "ui", "ui-once") == "Accepted",
                            "Reapplying an unchanged configuration broke idempotency");
                    require(session.report().value("snapshot").toObject().value("completed").toInt()
                                == 1,
                            "Unchanged configuration replay captured again");
                    session.configure_snapshot(folder + "/snapshots-other");
                    require(interaction->request("Snapshot", "ui", "ui-once") == "Conflict",
                            "UI request identity accepted a changed configuration");
                    session.configure_snapshot(folder + "/snapshots");
                    require(interaction->request("RecordingStart") == "Accepted",
                            "Record start rejected");
                    stage = 2;
                }
                else if (stage == 2 && latest("recording").value("state") == "Running")
                {
                    require(interaction->requestPublishing(endpoint, 1000000, 15, false)
                                == "Accepted",
                            "Concurrent publish start rejected");
                    stage = 3;
                }
                else if (stage == 3 && latest("publishing").value("state") == "Running"
                         && session.publisher()->property("videoBuffers").toDouble() > 20)
                {
                    const auto record = latest("recording");
                    const auto cancelled =
                        dispatch({{"command_type", "cancel"},
                                  {"task_id", record.value("task_id")},
                                  {"runtime_epoch", session.task_report().value("runtime_epoch")}});
                    require(cancelled.value("ok").toBool(),
                            "Canonical record cancellation rejected");
                    stage = 4;
                }
                else if (stage == 4 && latest("recording").value("state") == "Completed")
                {
                    require(get(latest("recording")).value("artifact").toString().endsWith(".mp4"),
                            "Commit-winning cancellation lost its artifact");
                    publish_frames = session.publisher()->property("videoBuffers").toLongLong();
                    checkpoint.start();
                    stage = 5;
                }
                else if (stage == 5 && checkpoint.elapsed() > 700)
                {
                    require(session.publisher()->property("videoBuffers").toLongLong()
                                > publish_frames + 5,
                            "Stopping recording stopped the publisher");
                    require(interaction->request("PublishingStop") == "Accepted",
                            "Publish stop rejected");
                    stage = 6;
                }
                else if (stage == 6 && latest("publishing").value("state") == "Cancelled")
                {
                    require(session.report().value("source_instances").toInt() == 1,
                            "Parallel tasks opened more than one video source");
                    require(interaction->request("RecordingStart") == "Accepted",
                            "Second record rejected");
                    const auto task = latest("recording");
                    require(
                        dispatch({{"command_type", "cancel"},
                                  {"task_id", task.value("task_id")},
                                  {"runtime_epoch", session.task_report().value("runtime_epoch")}})
                            .value("ok")
                            .toBool(),
                        "Cancellation during preparation rejected");
                    stage = 7;
                }
                else if (stage == 7 && latest("recording").value("state") == "Completed")
                {
                    require(!session.recording()->property("active").toBool()
                                && !session.publisher()->property("active").toBool(),
                            "Backend cleanup incomplete");
                    if (long_run)
                    {
                        auto* recorder =
                            qobject_cast<rkrobot::QtRecordingController*>(session.recording());
                        require(recorder->set_recording_policy(true, 3, false, 20, 7),
                                "Continuous recording policy rejected");
                        require(interaction->request("RecordingStart") == "Accepted",
                                "Long-running recording rejected");
                        checkpoint.start();
                        stage = 8;
                    }
                    else
                    {
                        completed = true;
                        app.quit();
                    }
                }
                else if (stage == 8 && checkpoint.elapsed() > 32000)
                {
                    require(latest("recording").value("state") == "Running",
                            "Interactive recording inherited the legacy 30-second TTL");
                    require(session.report()
                                    .value("recording")
                                    .toObject()
                                    .value("segments_completed")
                                    .toInt()
                                >= 8,
                            "Continuous recording did not publish segments");
                    require(interaction->request("RecordingStop") == "Accepted",
                            "Long recording stop rejected");
                    stage = 9;
                }
                else if (stage == 9 && latest("recording").value("state") == "Completed")
                {
                    require(!session.recording()->property("active").toBool(),
                            "Long record cleanup incomplete");
                    completed = true;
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
    const auto result = app.exec();
    session.shutdown();
    auto report = session.report();
    report.insert("unified_test_passed", completed);
    report.insert("unified_test_stage", int(stage));
    report.insert("unified_test_error", failure);
    QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
    return result == 0 && completed ? 0 : 1;
}
