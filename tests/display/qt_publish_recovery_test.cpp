#include "qt_publish_controller.hpp"
#include "shared_video_source.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QTimer>
#include <csignal>
#include <iostream>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc != 2)
    {
        return 2;
    }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);
    auto source = std::make_shared<rkrobot::SharedVideoSource>(false);
    rkrobot::QtPublishController publisher;
    publisher.start(source, QString::fromLocal8Bit(argv[1]), 1000000, 30, false);
    QString previous;
    int attempts = 0;
    bool cancelled = false;
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                source->check();
                if (!cancelled && (interrupted || elapsed.elapsed() > 25000))
                {
                    publisher.stop();
                    cancelled = true;
                }
                publisher.poll();
                auto report = publisher.report();
                const auto current_attempts = report.value("attempts").toInt();
                if (publisher.phase() != previous || current_attempts != attempts)
                {
                    report.insert("generation", report.value("attempt_generation"));
                    report.insert("source_frames", static_cast<qint64>(source->snapshot().frames));
                    std::cout << QJsonDocument(report).toJson(QJsonDocument::Compact).constData()
                              << std::endl;
                    previous = publisher.phase();
                    attempts = current_attempts;
                }
                if (!publisher.active())
                {
                    app.exit(publisher.phase() == "Stopped" ? 0 : 1);
                }
            }
            catch (const std::exception&)
            {
                app.exit(1);
            }
        });
    timer.start(15);
    const auto result = app.exec();
    publisher.shutdown();
    return result == 0 && source->close() ? 0 : 1;
}
