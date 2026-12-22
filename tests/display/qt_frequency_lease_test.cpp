#include "qt_video_session.hpp"
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QTextStream>
#include <atomic>
#include <fstream>
#include <gst/gst.h>
#include <stdexcept>
#include <sys/stat.h>

namespace
{
void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

unsigned minimum()
{
    std::ifstream file("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq");
    unsigned value{};
    require(bool(file >> value), "Cannot observe real policy4 floor");
    return value;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2 && argc != 3)
    {
        return 2;
    }
    const bool crash = argc == 3 && QString::fromLocal8Bit(argv[2]) == "--crash";
    const QString folder = QString::fromLocal8Bit(argv[1]);
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    require(QDir().mkpath(folder) && chmod(folder.toLocal8Bit().constData(), 0700) == 0,
            "Fixture directory unavailable");
    const unsigned baseline = minimum();
    require(baseline < 1200000, "Fixture needs an initially unboosted policy4");
    std::atomic<unsigned> memory_mib{2048};
    rkrobot::QtVideoSession session("test");
    session.configure_resource_reader(
        [&]
        {
            return rkrobot::ResourceSample{true,
                                           4096ull * 1048576,
                                           std::uint64_t(memory_mib.load()) * 1048576,
                                           256ull * 1048576,
                                           10.0,
                                           40000};
        });
    session.enable_frequency_guard();
    session.configure_recording(folder + "/recordings", false);
    session.configure_task_journal(folder + "/private/tasks.sqlite");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML did not load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Video surface unavailable");
    session.attach(window, surface);
    unsigned stage = 0;
    qulonglong checkpoint = 0;
    bool passed = false;
    QString failure;
    QElapsedTimer deadline;
    deadline.start();
    auto write_report = [&]
    {
        auto report = session.report();
        report.insert("frequency_test_passed", passed);
        report.insert("frequency_test_stage", int(stage));
        report.insert("frequency_test_error", failure);
        report.insert("frequency_baseline_khz", int(baseline));
        QFile file(folder + "/report.json");
        require(file.open(QIODevice::WriteOnly), "Report unavailable");
        file.write(QJsonDocument(report).toJson());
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
                require(deadline.elapsed() < 25000, "Frequency fixture deadline exceeded");
                require(session.phase() != "Error", "Preview failed");
                const auto resource = session.task_report().value("resources").toObject();
                const auto lease = resource.value("frequency_lease").toObject();
                const auto record =
                    session.task_report().value("latest").toObject().value("recording").toObject();
                if (stage == 0 && session.phase() == "Playing" && session.rendered_frames() > 10
                    && lease.value("state") == "Idle" && resource.value("admit_new").toBool())
                {
                    require(minimum() == baseline, "Observe preview unexpectedly boosted CPU");
                    require(session.submit_media_task(rkrobot::TaskKind::Recording, {}, "record")
                                == "Accepted",
                            "Recording refused");
                    stage = 1;
                }
                else if (stage == 1 && record.value("state") == "Running"
                         && lease.value("state") == "Active")
                {
                    require(minimum() == 1200000, "Lease acknowledgment without real floor change");
                    if (crash)
                    {
                        write_report();
                        QFile marker(folder + "/kill-ready");
                        require(marker.open(QIODevice::WriteOnly), "Kill marker unavailable");
                        marker.write("Lease Active; synthetic recording Running\n");
                        stage = 90; // Parent must kill this actual UI/socket owner.
                    }
                    else
                    {
                        checkpoint = session.rendered_frames();
                        memory_mib = 128;
                        stage = 2;
                    }
                }
                else if (stage == 2 && resource.value("pressure") == "Critical"
                         && lease.value("state") == "Idle")
                {
                    require(minimum() == baseline, "Pressure did not release the CPU floor");
                    require(record.value("state") == "Running",
                            "Pressure stopped existing recording");
                    memory_mib = 2048;
                    stage = 3;
                }
                else if (stage == 3 && resource.value("pressure") == "Normal"
                         && lease.value("state") == "Active")
                {
                    require(minimum() == 1200000, "Healthy active demand did not reacquire lease");
                    require(session.rendered_frames() > checkpoint + 60,
                            "Frequency recovery blocked rendering");
                    require(session.stop_media_task(rkrobot::TaskKind::Recording) == "Accepted",
                            "Recording stop refused");
                    stage = 4;
                }
                else if (stage == 4 && record.value("state") == "Completed"
                         && lease.value("state") == "Idle")
                {
                    require(minimum() == baseline, "Completed task left CPU floor active");
                    require(session.phase() == "Playing", "Finishing recording stopped preview");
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
    write_report();
    QTextStream(stdout) << "Frequency fixture stage " << stage << ": " << failure << '\n';
    return result == 0 && passed ? 0 : 1;
}
