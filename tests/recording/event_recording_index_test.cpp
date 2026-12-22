#include "event_clip_store.hpp"
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QTextStream>
#include <sqlite3.h>
#include <fcntl.h>
#include <unistd.h>
#include <set>
#include <stdexcept>

namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        return 2;
    }
    try
    {
        const std::string directory = argv[1];
        QFile source(QString::fromLocal8Bit(argv[2]));
        require(source.open(QIODevice::ReadOnly), "Cannot read one-frame MP4 fixture");
        const auto bytes = source.readAll();
        require(!bytes.isEmpty() && bytes.size() < 1024 * 1024, "Small real MP4 fixture required");
        const auto now = QDateTime::currentMSecsSinceEpoch();
        rkrobot::RecordingStoragePolicy policy{1024 * 1024, 64 * 1024 * 1024, 0};
        {
            rkrobot::EventClipStore store(directory, policy);
            for (unsigned index = 0; index < 25; ++index)
            {
                const auto name = "recording-event-index-" + std::to_string(index) + ".mp4";
                store.begin(name);
                require(write(store.file(), bytes.constData(), bytes.size()) == bytes.size(),
                        "Fixture write failed");
                const auto kind = index % 3 == 0 ? "person" : index % 3 == 1 ? "motion" : "manual";
                QJsonObject metadata{
                    {"schema", 1},
                    {"fixture", true},
                    {"events",
                     QJsonArray{QJsonObject{
                         {"key", QString::number(index)},
                         {"kind", kind},
                         {"trigger_utc_ms", QString::number(now - qint64(index) * 3600000)}}}}};
                store.commit(metadata);
            }
            const auto first = store.search({}, 0, 0);
            const auto next = first.value("next_cursor").toString();
            require(first.value("recent").toArray().size() == 20 && !next.isEmpty(),
                    "First page is not bounded to 20");
            const auto second = store.search({}, 0, 0, next.toStdString());
            require(second.value("recent").toArray().size() == 5
                        && second.value("next_cursor").toString().isEmpty(),
                    "Second page is incorrect");
            std::set<QString> names;
            for (const auto& row : first.value("recent").toArray())
            {
                names.insert(row.toObject().value("artifact").toString());
            }
            for (const auto& row : second.value("recent").toArray())
            {
                names.insert(row.toObject().value("artifact").toString());
            }
            require(names.size() == 25, "Paging repeated or lost a clip");
            require(store.search("person", 0, 0).value("recent").toArray().size() == 9,
                    "Kind query incorrect");
            require(store.search({}, now - 5 * 3600000ll, now).value("recent").toArray().size()
                        == 6,
                    "Time query incorrect");
            require(
                store.search("motion", now - 5 * 3600000ll, now).value("recent").toArray().size()
                    == 2,
                "Combined query incorrect");
            auto pinned = store.open_committed("recording-event-index-0.mp4");
            require(pinned && pinned->unchanged(), "Indexed read capability failed");
            bool rejected = false;
            try
            {
                store.open_committed("../outside.mp4");
            }
            catch (const std::exception&)
            {
                rejected = true;
            }
            require(rejected, "Unsafe file request was accepted");
        }
        // Rebuild only the event index from durable manifests, preserving the
        // existing recording identity table. This is not media generation.
        sqlite3* database = nullptr;
        require(sqlite3_open((directory + "/.recordings.sqlite3").c_str(), &database) == SQLITE_OK,
                "Index open failed");
        require(sqlite3_exec(database, "DELETE FROM event_clips", nullptr, nullptr, nullptr)
                    == SQLITE_OK,
                "Index reset failed");
        sqlite3_close(database);
        {
            rkrobot::EventClipStore recovered(directory, policy);
            const auto first = recovered.search({}, 0, 0);
            const auto next = first.value("next_cursor").toString();
            require(first.value("recent").toArray().size() == 20
                        && recovered.search({}, 0, 0, next.toStdString())
                                   .value("recent")
                                   .toArray()
                                   .size()
                               == 5,
                    "Event index rebuild lost entries");
            require(unlink((directory + "/recording-event-index-0.mp4").c_str()) == 0,
                    "Missing-file injection failed");
            const int changed =
                open((directory + "/recording-event-index-1.mp4").c_str(), O_WRONLY | O_APPEND);
            require(changed >= 0 && write(changed, "X", 1) == 1, "Changed-file injection failed");
            close(changed);
            const auto rows = recovered.search({}, 0, 0).value("recent").toArray();
            require(rows[0].toObject().value("status") == "Missing"
                        && rows[1].toObject().value("status") == "Changed",
                    "Invalid files appeared ready");
            QTextStream(stdout) << "PASS: type/time query, 20+5 paging, pinned read, index "
                                   "rebuild, missing and changed identities\n";
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        QTextStream(stderr) << error.what() << '\n';
        return 1;
    }
}
