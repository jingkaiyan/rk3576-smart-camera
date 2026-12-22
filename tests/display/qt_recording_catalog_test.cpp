#include "qt_recording_controller.hpp"
#include "shared_video_source.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <gst/gst.h>
#include <sys/stat.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace
{
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void require(bool ok, const char* detail)
{
    if (!ok)
    {
        throw std::runtime_error(detail);
    }
}

template <class Predicate> void until(rkrobot::QtRecordingController& controller, Predicate done)
{
    const auto deadline = Clock::now() + 15s;
    while (!done())
    {
        controller.poll();
        QCoreApplication::processEvents();
        require(Clock::now() < deadline, "Qt catalog test deadline exceeded");
        std::this_thread::sleep_for(10ms);
    }
}

QJsonObject storage(const rkrobot::QtRecordingController& controller)
{
    return controller.report().value("catalog").toObject();
}

std::string record(rkrobot::QtRecordingController& controller,
                   const std::shared_ptr<rkrobot::SharedVideoSource>& source,
                   bool clean_storage = false)
{
    controller.start(source);
    until(controller,
          [&]
          {
              return controller.phase() == "Recording" || controller.phase() == "Error";
          });
    require(controller.phase() == "Recording", controller.detail().toStdString().c_str());
    if (clean_storage)
    {
        controller.refresh_recordings();
        until(controller,
              [&]
              {
                  return storage(controller).value("pending").toInt() == 0;
              });
        require(storage(controller).value("partial").toInt() == 1,
                "active partial was not observed by reconciliation");
        require(!controller.catalog_needs_attention(), "active partial caused a false warning");
    }
    const auto began = source->snapshot().frames;
    until(controller,
          [&]
          {
              return source->snapshot().frames >= began + 30 || controller.phase() == "Error";
          });
    controller.stop();
    until(controller,
          [&]
          {
              return !controller.active();
          });
    require(controller.phase() == "Completed", controller.detail().toStdString().c_str());
    require(!controller.artifact().isEmpty() && controller.failure_reason().isEmpty(),
            "committed file reported as recording failure");
    return controller.artifact().toStdString();
}

void wait_catalog(rkrobot::QtRecordingController& controller)
{
    until(controller,
          [&]
          {
              const auto state = storage(controller);
              return state.value("phase").toString() != "Starting"
                     && state.value("pending").toInt() == 0;
          });
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication application(argc, argv);
    gst_init(nullptr, nullptr);
    try
    {
        require(argc == 2, "Usage: qt_recording_catalog_test NEW_PRIVATE_DIRECTORY");
        const fs::path directory = fs::absolute(argv[1]);
        require(!fs::exists(directory), "test output directory must be fresh");
        fs::create_directories(directory / "valid");
        fs::create_directories(directory / "broken-index");
        ::chmod(directory.c_str(), 0700);
        ::chmod((directory / "valid").c_str(), 0700);
        ::chmod((directory / "broken-index").c_str(), 0700);
        auto source = std::make_shared<rkrobot::SharedVideoSource>(false);
        std::string normal, unindexed, resumed;
        QJsonObject valid_report, broken_report, resumed_report;
        {
            rkrobot::QtRecordingController controller(false);
            controller.configure(QString::fromStdString((directory / "valid").string()), false);
            wait_catalog(controller);
            require(storage(controller).value("phase").toString() == "Ready",
                    "new catalog unavailable");
            normal = record(controller, source, true);
            wait_catalog(controller);
            const auto state = storage(controller);
            require(state.value("ready").toInt() == 1
                        && state.value("last_indexed_artifact").toString().toStdString() == normal,
                    "Qt completed event not indexed");
            require(!controller.catalog_needs_attention(), "valid storage falsely warned");
            valid_report = controller.report();
        }
        {
            rkrobot::QtRecordingController restarted(false);
            restarted.configure(QString::fromStdString((directory / "valid").string()), false);
            wait_catalog(restarted);
            require(storage(restarted).value("ready").toInt() == 1
                        && storage(restarted).value("latest_artifact").toString().toStdString()
                               == normal,
                    "restart failed to restore durable inventory");
            fs::rename(directory / "valid" / normal, directory / "temporarily-moved.mp4");
            restarted.refresh_recordings();
            wait_catalog(restarted);
            require(storage(restarted).value("missing").toInt() == 1
                        && restarted.catalog_needs_attention(),
                    "missing file did not warn");
            fs::rename(directory / "temporarily-moved.mp4", directory / "valid" / normal);
            restarted.refresh_recordings();
            wait_catalog(restarted);
            require(storage(restarted).value("ready").toInt() == 1
                        && !restarted.catalog_needs_attention(),
                    "identity restoration not detected");
        }
        const auto database = directory / "broken-index/.recordings.sqlite3";
        {
            std::ofstream corrupt(database);
            corrupt << "not a sqlite database";
        }
        ::chmod(database.c_str(), 0600);
        {
            rkrobot::QtRecordingController controller(false);
            controller.configure(QString::fromStdString((directory / "broken-index").string()),
                                 false);
            wait_catalog(controller);
            require(storage(controller).value("phase").toString() == "Error",
                    "corrupt catalog not rejected");
            unindexed = record(controller, source);
            wait_catalog(controller);
            require(fs::file_size(directory / "broken-index" / unindexed) > 0
                        && controller.catalog_needs_attention(),
                    "index error hid committed file");
            broken_report = controller.report();
        }
        fs::rename(database, database.string() + ".corrupt"); // Preserve the corrupt evidence.
        {
            rkrobot::QtRecordingController controller(false);
            controller.configure(QString::fromStdString((directory / "broken-index").string()),
                                 false);
            wait_catalog(controller);
            require(storage(controller).value("orphan").toInt() == 1
                        && storage(controller).value("ready").toInt() == 0,
                    "unverified orphan automatically promoted");
            resumed = record(controller, source);
            wait_catalog(controller);
            require(storage(controller).value("ready").toInt() == 1
                        && storage(controller).value("orphan").toInt() == 1,
                    "new recording did not recover after index repair");
            resumed_report = controller.report();
        }
        require(source->snapshot().subscribers == 0 && source->close(),
                "capture subscriber leaked");
        const QJsonObject report{{"passed", true},
                                 {"valid", valid_report},
                                 {"broken_index", broken_report},
                                 {"resumed", resumed_report},
                                 {"microphone_opened", false},
                                 {"camera_opened", false}};
        const auto json = QJsonDocument(report).toJson(QJsonDocument::Compact);
        std::ofstream output(directory / "result.json");
        output << json.constData() << '\n';
        require(bool(output), "acceptance report unavailable");
        std::cout << json.constData() << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
