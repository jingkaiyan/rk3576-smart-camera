#include "qt_roi_capture.hpp"
#include "qt_event_log.hpp"
#include "qt_snapshot_controller.hpp"
#include "shared_video_source.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QTextStream>
#include <QThread>
#include <gst/gst.h>
#include <stdexcept>

void require(bool ok, const char* detail)
{
    if (!ok)
    {
        throw std::runtime_error(detail);
    }
}

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    if (argc != 2)
    {
        return 2;
    }
    try
    {
        QDir directory(QString::fromLocal8Bit(argv[1]));
        require(directory.isAbsolute() && QDir().mkpath(directory.absolutePath()),
                "Output missing");
        auto source = std::make_shared<rkrobot::SharedVideoSource>(false);
        rkrobot::QtSnapshotController snapshot;
        snapshot.configure(directory.absolutePath());
        rkrobot::QtRoiCapture action(snapshot,
                                     [&]
                                     {
                                         return source;
                                     });
        rkrobot::QtEventLog log;
        log.configure(directory.filePath("events.sqlite"));
        QObject::connect(
            &action, &rkrobot::QtRoiCapture::eventRecorded, &log, &rkrobot::QtEventLog::append);
        rkrobot::RoiMonitor monitor;
        monitor.set_enabled(true);
        action.arm(true, 0);
        const std::vector<rkrobot::Detection> person{{.3f, .3f, .2f, .2f, .9f, 0}};
        monitor.observe(1, 0, person, 1000);
        action.update(monitor.snapshot(), true, false, 1000);
        require(!snapshot.active(), "Candidate triggered before dwell");
        monitor.observe(2, 0, person, 1250);
        monitor.observe(3, 0, person, 1500);
        action.update(monitor.snapshot(), true, false, 1500);
        require(snapshot.active(), "Entered event did not start JPEG");
        action.arm(false, monitor.snapshot().entered);
        QElapsedTimer deadline;
        deadline.start();
        while (snapshot.active() && deadline.elapsed() < 5000)
        {
            snapshot.poll();
            action.settle();
            QThread::msleep(10);
        }
        action.settle();
        require(snapshot.phase() == "Completed" && action.report().value("saved").toInt() == 1,
                "Automatic JPEG not committed");
        require(!action.enabled(), "Completion rearmed disabled action");
        const auto saved_artifact = snapshot.artifact();
        const QImage image(saved_artifact);
        require(!image.isNull() && image.width() == 640 && image.height() == 360,
                "Automatic JPEG did not decode at source size");
        require(source->snapshot().subscribers == 0, "Snapshot subscriber leaked");
        action.arm(true, monitor.snapshot().entered);
        action.update(monitor.snapshot(), true, false, 20000);
        require(!snapshot.active(), "Rearming replayed an old entry");
        auto next = monitor.snapshot();
        ++next.entered;
        action.update(next, true, true, 20000);
        action.update(next, true, false, 21000);
        require(!snapshot.active(), "Busy event replayed after the task ended");
        ++next.entered;
        action.update(next, false, false, 22000);
        require(!snapshot.active(), "Stale input started capture");
        QFile blocker(directory.filePath("blocked-output"));
        require(blocker.open(QIODevice::WriteOnly), "Failure fixture missing");
        blocker.close();
        snapshot.configure(blocker.fileName());
        ++next.entered;
        action.update(next, true, false, 23000);
        require(action.report().value("failed").toInt() == 1
                    && !action.report().value("pending").toBool(),
                "Setup failure remained pending");
        const auto before = source->snapshot().frames;
        QThread::msleep(150);
        source->check();
        require(source->snapshot().frames > before && source->close(),
                "Action interrupted or retained the shared input");
        log.close();
        require(log.report().value("written").toInt() == 6
                    && log.report().value("errors").toInt() == 0,
                "Capture result history was not committed");
        rkrobot::QtEventLog reopened;
        reopened.configure(directory.filePath("events.sqlite"));
        QElapsedTimer open_deadline;
        open_deadline.start();
        while (reopened.report().value("phase").toString() == "Starting"
               && open_deadline.elapsed() < 3000)
        {
            reopened.poll();
            QThread::msleep(10);
        }
        bool saved_path_found = false;
        for (const auto& row : reopened.events())
        {
            const auto event = row.toMap();
            saved_path_found = saved_path_found
                               || (event.value("kind") == "capture_saved"
                                   && event.value("artifact").toString() == saved_artifact);
        }
        require(saved_path_found && reopened.events().size() >= 6,
                "Reopened history lost artifact link");
        reopened.close();
        auto report = action.report();
        report.insert("event_log", log.report());
        report.insert("history_reopened", saved_path_found);
        report.insert("roi_capture_test_completed", true);
        report.insert("jpeg_width", image.width());
        report.insert("jpeg_height", image.height());
        report.insert("scope", "synthetic person events and test-pattern source; no camera/MIC");
        QTextStream(stdout) << QJsonDocument(report).toJson(QJsonDocument::Compact) << '\n';
        return 0;
    }
    catch (const std::exception& failure)
    {
        QTextStream(stderr) << failure.what() << '\n';
        return 1;
    }
}
