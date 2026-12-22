#include "qt_snapshot_controller.hpp"
#include "shared_video_source.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QJsonDocument>
#include <QThread>
#include <QTextStream>
#include <gst/gst.h>
#include <sys/stat.h>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

void await(rkrobot::QtSnapshotController& capture)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (capture.active() && elapsed.elapsed() < 5000)
    {
        capture.poll();
        QThread::msleep(10);
    }
    require(!capture.active(), "Snapshot request did not finish");
}
} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    if (argc == 3 && QString::fromLocal8Bit(argv[1]) == "--verify")
    {
        QImageReader reader(QString::fromLocal8Bit(argv[2]));
        const bool jpeg = reader.format().toLower() == "jpeg";
        const auto image = reader.read();
        const bool passed =
            jpeg && !image.isNull() && image.width() == 1280 && image.height() == 720;
        QTextStream(stdout) << QJsonDocument(QJsonObject{{"jpeg_decoded", passed},
                                                         {"width", image.width()},
                                                         {"height", image.height()}})
                                   .toJson(QJsonDocument::Compact)
                            << '\n';
        return passed ? 0 : 1;
    }
    const bool camera = argc == 3 && QString::fromLocal8Bit(argv[1]) == "--camera";
    if (argc != 2 && !camera)
    {
        return 2;
    }
    try
    {
        const QDir directory(QString::fromLocal8Bit(argv[camera ? 2 : 1]));
        require(directory.isAbsolute() && QDir().mkpath(directory.absolutePath()),
                "Test output unavailable");
        auto source = std::make_shared<rkrobot::SharedVideoSource>(camera, "1080p60");
        if (camera)
        {
            // Let 3A converge before assessing a newly started camera stream.
            for (int i = 0; i < 30; ++i)
            {
                QThread::msleep(100);
                source->check();
            }
        }
        rkrobot::QtSnapshotController capture;
        capture.configure(directory.absolutePath());
        for (int iteration = 0; iteration < (camera ? 1 : 3); ++iteration)
        {
            capture.start(source);
            capture.start(source); // A busy request must not create a second worker.
            await(capture);
            require(capture.phase() == "Completed", capture.detail().toLocal8Bit().constData());
            const QImage image(capture.artifact());
            require(!image.isNull() && image.width() == (camera ? 1920 : 640)
                        && image.height() == (camera ? 1080 : 360),
                    "Saved JPEG is not a decodable source-size image");
            const auto report = capture.report();
            require(report.value("width").toInt() == image.width()
                        && report.value("height").toInt() == image.height()
                        && report.value("jpeg_bytes").toVariant().toLongLong()
                               == QFile(capture.artifact()).size()
                        && report.value("jpeg_quality").toInt() == 90,
                    "Snapshot metadata differs from the saved JPEG");
            require(camera || image.pixelColor(10, 10) != image.pixelColor(500, 10),
                    "Synthetic color content missing");

            const auto white = image.pixelColor(10, 10);
            require(camera || (white.red() > 245 && white.green() > 245 && white.blue() > 245),
                    "JPEG snapshot white range is compressed");

            struct stat metadata
            {
            };

            require(::stat(capture.artifact().toLocal8Bit().constData(), &metadata) == 0
                        && (metadata.st_mode & 0777) == 0600,
                    "JPEG permissions differ from 0600");
            require(source->snapshot().subscribers == 0, "Snapshot branch was not released");
        }
        if (camera)
        {
            require(source->close(), "Camera cleanup failed");
            QTextStream(stdout) << QJsonDocument(capture.report()).toJson(QJsonDocument::Compact)
                                << '\n';
            return 0;
        }
        require(capture.report().value("completed").toInt() == 3, "Busy request was not bounded");
        capture.start(source);
        capture.shutdown();
        require(!capture.active() && source->snapshot().subscribers == 0,
                "Cancellation leaked a subscriber");
        const auto before = source->snapshot().frames;
        QThread::msleep(100);
        source->check();
        require(source->snapshot().frames > before, "Snapshot stopped the shared input");
        QFile blocker(directory.filePath("not-a-directory"));
        require(blocker.open(QIODevice::WriteOnly), "Cannot create failure fixture");
        blocker.close();
        capture.configure(blocker.fileName());
        capture.start(source);
        require(capture.phase() == "Error" && !capture.active(),
                "Invalid destination was accepted");
        require(source->snapshot().subscribers == 0 && source->close(), "Source cleanup failed");
        QTextStream(stdout) << "PASS: JPEG decode/color/permissions, busy limit, cancel, shared "
                               "ownership, invalid destination\n";
    }
    catch (const std::exception& error)
    {
        QTextStream(stderr) << error.what() << '\n';
        return 1;
    }
    gst_deinit();
    return 0;
}
