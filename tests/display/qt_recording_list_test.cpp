#include "qt_recording_controller.hpp"
#include "recording_catalog.hpp"
#include "qt_video_session.hpp"
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <gst/gst.h>
#include <sqlite3.h>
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
using namespace std::chrono_literals;

void require(bool ok, const char* detail)
{
    if (!ok)
    {
        throw std::runtime_error(detail);
    }
}

template <class Predicate> void until(Predicate done)
{
    const auto deadline = std::chrono::steady_clock::now() + 15s;
    while (!done())
    {
        QCoreApplication::processEvents();
        require(std::chrono::steady_clock::now() < deadline, "Qt list test deadline exceeded");
        std::this_thread::sleep_for(10ms);
    }
}

bool contains_text(QQuickItem* parent, const QString& text)
{
    // ListView owns delegates through its visual content item, which does not
    // necessarily match the QObject parent chain.
    if (parent->property("text").toString() == text)
    {
        return true;
    }
    for (auto* child : parent->childItems())
    {
        if (contains_text(child, text))
        {
            return true;
        }
    }
    return false;
}

QJsonObject historical_pages(rkrobot::QtVideoSession& session,
                             rkrobot::QtRecordingController& recording,
                             QQuickWindow* window,
                             const fs::path& directory,
                             const fs::path& seed)
{
    const auto history = directory / "history";
    fs::create_directory(history);
    ::chmod(history.c_str(), 0700);
    std::vector<std::string> names;
    {
        // Each fixture is a byte-identical copy of a synthetic MP4 already
        // published in this test. Never borrow real user recordings.
        rkrobot::RecordingCatalog catalog(history);
        until(
            [&]
            {
                return catalog.snapshot().phase == "Ready";
            });
        for (unsigned i = 0; i < 45; ++i)
        {
            const auto name = "recording-history-" + std::string(i < 10 ? "0" : "")
                              + std::to_string(i) + "-1.mp4";
            names.push_back(name);
            fs::copy_file(seed, history / name);
            require(catalog.index_committed(name), "history fixture not queued");
            until(
                [&]
                {
                    return catalog.snapshot().pending == 0;
                });
            require(catalog.snapshot().phase == "Ready", "history fixture not indexed");
        }
    }
    sqlite3* database = nullptr;
    require(sqlite3_open((history / ".recordings.sqlite3").c_str(), &database) == SQLITE_OK,
            "history order fixture open failed");
    const int changed =
        sqlite3_exec(database, "UPDATE recordings SET saved_ms=1000", nullptr, nullptr, nullptr);
    sqlite3_close(database);
    require(changed == SQLITE_OK, "history order fixture failed");
    auto* list = window->findChild<QObject*>("recordingsList");
    auto* next = window->findChild<QObject*>("nextRecordingsButton");
    auto* previous = window->findChild<QObject*>("previousRecordingsButton");
    auto* first = window->findChild<QObject*>("firstRecordingsButton");
    require(list && next && previous && first, "page buttons unavailable");
    session.configure_recording(QString::fromStdString(history.string()), false);
    auto wait_page = [&](unsigned page, int count)
    {
        until(
            [&]
            {
                return !recording.catalog_busy() && recording.catalog_page() == page
                       && list->property("count").toInt() == count;
            });
    };
    auto click = [](QObject* button)
    {
        until(
            [&]
            {
                return button->property("enabled").toBool();
            });
        require(QMetaObject::invokeMethod(button, "clicked"), "page action unavailable");
    };
    wait_page(1, 20);
    const auto first_page = recording.report();
    require(!previous->property("enabled").toBool(), "first-page previous action enabled");
    const double bottom =
        list->property("contentHeight").toDouble() - list->property("height").toDouble();
    require(bottom > 0, "scroll fixture did not overflow the page viewport");
    list->setProperty("contentY", bottom);
    click(next);
    wait_page(2, 20);
    until(
        [&]
        {
            return list->property("contentY").toDouble() < 1.0;
        });
    const auto middle = recording.report();
    require(recording.recent_recordings()[0].toMap()["artifact"].toString()
                == QString::fromStdString(names[24]),
            "page two first entry incorrect");

    // Record a new synthetic clip while viewing historical metadata.
    session.startRecording();
    until(
        [&]
        {
            return recording.phase() == "Recording" || recording.phase() == "Error";
        });
    require(recording.phase() == "Recording", "recording during historical browse failed");
    const auto frames = session.rendered_frames();
    until(
        [&]
        {
            return session.rendered_frames() >= frames + 30;
        });
    recording.stop();
    until(
        [&]
        {
            return !recording.active() && !recording.catalog_busy();
        });
    require(recording.phase() == "Completed", "history recording failed to commit");
    const auto new_recording = recording.report();
    require(recording.catalog_page() == 2
                && recording.recent_recordings()[0].toMap()["artifact"].toString()
                       == QString::fromStdString(names[24]),
            "new recording shifted page two");
    // The worker may finish just before the next GUI notification is delivered.
    until(
        [&]
        {
            return next->property("enabled").toBool() && !recording.catalog_busy();
        });
    require(
        window->grabWindow().save(QString::fromStdString((directory / "page-two.png").string())),
        "page two screenshot unavailable");
    require(sqlite3_open((history / ".recordings.sqlite3").c_str(), &database) == SQLITE_OK,
            "history contention database open failed");
    require(sqlite3_exec(database, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK,
            "history contention fixture failed");
    click(next);
    require(!recording.next_recordings(), "second navigation queued during an active query");
    until(
        [&]
        {
            return !recording.catalog_busy()
                   && recording.report()["catalog"].toObject()["phase"] == "Error"
                   && list->property("count").toInt() == 0;
        });
    const auto failed_navigation = recording.report();
    require(recording.catalog_page() == 2, "failed navigation advanced the page");
    sqlite3_exec(database, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(database);
    auto* refresh = window->findChild<QObject*>("refreshRecordingsButton");
    require(refresh, "refresh button unavailable during recovery");
    click(refresh);
    wait_page(2, 20);
    require(recording.report()["catalog"].toObject()["page_after"]
                == middle["catalog"].toObject()["page_after"],
            "query retry reset history page");
    const auto recovered_navigation = recording.report();
    click(next);
    wait_page(3, 5);
    const auto last_page = recording.report();
    require(!next->property("enabled").toBool(), "last-page next action enabled");
    require(!recording.next_recordings(), "last page overflow accepted");
    click(previous);
    wait_page(2, 20);
    require(recording.report()["catalog"].toObject()["page_after"]
                == middle["catalog"].toObject()["page_after"],
            "previous action changed anchor");
    click(first);
    wait_page(1, 20);
    require(recording.recent_recordings()[0].toMap()["artifact"].toString()
                == new_recording["artifact"].toString(),
            "latest page did not show new recording");
    return {{"first", first_page},
            {"middle", middle},
            {"last", last_page},
            {"new_recording", new_recording},
            {"failed_navigation", failed_navigation},
            {"recovered_navigation", recovered_navigation},
            {"latest", recording.report()},
            {"copied_fixture_count", 45},
            {"scroll_reset", true}};
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication application(argc, argv);
    gst_init(nullptr, nullptr);
    try
    {
        require(argc == 2, "Usage: qt_recording_list_test NEW_PRIVATE_DIRECTORY");
        const auto directory = fs::absolute(argv[1]);
        const auto media = directory / "media";
        require(!fs::exists(directory), "test output must be fresh");
        fs::create_directories(media);
        ::chmod(directory.c_str(), 0700);
        ::chmod(media.c_str(), 0700);
        rkrobot::QtVideoSession session("test");
        session.configure_recording(QString::fromStdString(media.string()), false);
        auto* recording = qobject_cast<rkrobot::QtRecordingController*>(session.recording());
        require(recording, "recording controller unavailable");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty("videoSession", &session);
        engine.load(QUrl("qrc:/qt_video.qml"));
        require(!engine.rootObjects().isEmpty(), "QML failed to load");
        auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        require(window, "QML window unavailable");
        auto* surface = window->findChild<QQuickItem*>("videoSurface");
        auto* list = window->findChild<QObject*>("recordingsList");
        auto* panel = window->findChild<QQuickItem*>("recordingsPanel");
        require(surface && list && panel, "QML recording panel unavailable");
        auto* open_button = window->findChild<QObject*>("openRecordingsButton");
        auto* refresh_button = window->findChild<QObject*>("refreshRecordingsButton");
        auto* close_button = window->findChild<QObject*>("closeRecordingsButton");
        require(open_button && refresh_button && close_button, "directory buttons unavailable");
        window->showNormal();
        window->resize(1024, 600);
        session.attach(window, surface);
        session.start();
        until(
            [&]
            {
                return session.phase() == "Playing" && session.rendered_frames() >= 10;
            });
        require(QMetaObject::invokeMethod(open_button, "clicked"), "directory action unavailable");
        until(
            [&]
            {
                return panel->isVisible() && list->property("count").toInt() == 0;
            });
        std::vector<std::string> names;
        QJsonArray completed;
        for (unsigned i = 0; i < 2; ++i)
        {
            session.startRecording();
            until(
                [&]
                {
                    return recording->phase() == "Recording" || recording->phase() == "Error";
                });
            require(recording->phase() == "Recording", "recording start failed");
            const auto began = session.rendered_frames();
            until(
                [&]
                {
                    return session.rendered_frames() >= began + 30;
                });
            recording->stop();
            until(
                [&]
                {
                    return !recording->active();
                });
            require(recording->phase() == "Completed", "recording commit failed");
            until(
                [&]
                {
                    return list->property("count").toInt() == int(i + 1);
                });
            names.push_back(recording->artifact().toStdString());
            completed.push_back(recording->report());
        }
        until(
            [&]
            {
                return contains_text(panel, "文件核对通过");
            });
        const auto valid = recording->report();
        const auto ready_rows = recording->recent_recordings();
        require(ready_rows.size() == 2
                    && ready_rows[0].toMap()["artifact"].toString()
                           == QString::fromStdString(names[1]),
                "newest row not displayed first");
        require(
            window->grabWindow().save(QString::fromStdString((directory / "ready.png").string())),
            "ready screenshot unavailable");

        // Preserve real MP4s while testing missing and substituted identities.
        fs::rename(media / names[0], directory / "held-first.mp4");
        fs::rename(media / names[1], directory / "held-second.mp4");
        {
            std::ofstream replacement(media / names[1]);
            replacement << "substituted file";
        }
        require(QMetaObject::invokeMethod(refresh_button, "clicked"), "refresh action unavailable");
        until(
            [&]
            {
                const auto rows = recording->recent_recordings();
                return rows.size() == 2 && rows[0].toMap()["status"] == "Changed"
                       && rows[1].toMap()["status"] == "Missing";
            });
        until(
            [&]
            {
                return contains_text(panel, "文件已变化") && contains_text(panel, "文件已丢失");
            });
        const auto changed = recording->report();
        require(
            window->grabWindow().save(QString::fromStdString((directory / "changed.png").string())),
            "changed screenshot unavailable");
        fs::remove(media / names[1]); // Only the test-created substitute.
        fs::rename(directory / "held-first.mp4", media / names[0]);
        fs::rename(directory / "held-second.mp4", media / names[1]);
        recording->refresh_recordings();
        until(
            [&]
            {
                const auto rows = recording->recent_recordings();
                const auto catalog = recording->report()["catalog"].toObject();
                return catalog["pending"].toInt() == 0 && rows.size() == 2
                       && rows[0].toMap()["status"] == "Ready"
                       && rows[1].toMap()["status"] == "Ready";
            });
        const auto restored = recording->report();
        const auto broken = directory / "broken-index";
        fs::create_directory(broken);
        ::chmod(broken.c_str(), 0700);
        {
            std::ofstream bad(broken / ".recordings.sqlite3");
            bad << "invalid sqlite";
        }
        ::chmod((broken / ".recordings.sqlite3").c_str(), 0600);
        session.configure_recording(QString::fromStdString(broken.string()), false);
        until(
            [&]
            {
                return recording->report()["catalog"].toObject()["phase"] == "Error"
                       && list->property("count").toInt() == 0;
            });
        require(recording->catalog_needs_attention(), "failed catalog did not warn");
        const auto failed = recording->report();
        session.configure_recording(QString::fromStdString(media.string()), false);
        until(
            [&]
            {
                return list->property("count").toInt() == 2
                       && !recording->catalog_needs_attention();
            });
        const auto pages =
            historical_pages(session, *recording, window, directory, media / names[0]);
        const auto before = session.rendered_frames();
        require(QMetaObject::invokeMethod(close_button, "clicked"), "return action unavailable");
        until(
            [&]
            {
                return !panel->isVisible() && session.rendered_frames() >= before + 12;
            });
        require(
            window->grabWindow().save(QString::fromStdString((directory / "preview.png").string())),
            "preview screenshot unavailable");
        session.shutdown();
        const QJsonObject report{{"passed", true},
                                 {"completed", completed},
                                 {"valid", valid},
                                 {"changed", changed},
                                 {"restored", restored},
                                 {"failed_catalog", failed},
                                 {"pages", pages},
                                 {"session", session.report()},
                                 {"camera_opened", false},
                                 {"microphone_opened", false}};
        std::ofstream output(directory / "result.json");
        output << QJsonDocument(report).toJson(QJsonDocument::Compact).constData() << '\n';
        require(bool(output), "result unavailable");
        std::cout
            << "PASS: Qt recording list, live updates, identity faults and preview recovery\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
