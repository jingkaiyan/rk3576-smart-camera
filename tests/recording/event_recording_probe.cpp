#include "event_recording.hpp"
#include "recording_export.hpp"
#include "object_detection.hpp"
#include <fstream>
#include <filesystem>
#include <cstdlib>
#include <QJsonDocument>
#include <QTextStream>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}

void wait_started(rkrobot::EventRecorder& recorder)
{
    for (unsigned attempt = 0; attempt < 1000; ++attempt)
    {
        if (recorder.snapshot().value("phase") != "Starting")
        {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    throw std::runtime_error("Event worker did not start");
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 5)
    {
        return 2;
    }
    gst_init(nullptr, nullptr);
    const std::string mode = argv[2];
    auto policy = rkrobot::EventRecordingPolicy{};
    if (const char* value = std::getenv("RK_TEST_EVENT_KEEP_FILES"))
        policy.keep_files = std::stoul(value);
    const bool recover_quota = mode == "short-quota-recover";
    const auto quota_fixture = std::filesystem::path(argv[1]) / "recording-quota-fixture-1.mp4";
    if (recover_quota)
    {
        policy.keep_files = 2;
        policy.storage = {8 * 1024 * 1024, 16 * 1024 * 1024, 0};
        std::ofstream(quota_fixture).put('x');
        std::filesystem::resize_file(quota_fixture, 12 * 1024 * 1024);
    }
    const bool short_test = mode.rfind("short-", 0) == 0;
    policy.fast_person_confirmation = short_test && mode != "short-base";
    std::array<rkrobot::Detection, 3> sequence{};
    for (auto& box : sequence)
        box = {0.10f, 0.15f, 0.20f, 0.40f, 0.90f, 0};
    if (mode == "short-alternate")
        sequence[1].x = 0.70f;
    if (mode == "short-replay")
    {
        if (argc != 5)
            return 2;
        std::ifstream input(argv[4]);
        for (auto& box : sequence)
            if (!(input >> box.x >> box.y >> box.width >> box.height >> box.score) || box.score < 0.80f)
                return 2;
    }
    if (mode == "quota")
    {
        policy.storage.file_bytes = 1024;
    }
    if (mode == "reserve")
    {
        policy.storage.reserve_bytes = 1ull << 50;
    }
    if (mode == "slow")
    {
        policy.queue_bytes = policy.ring_bytes = 1024 * 1024;
    }
    rkrobot::EventStoreHook hook = [mode](const char* stage)
    {
        const std::string point = stage;
        if ((mode == "crash-prepared" && point == "prepared")
            || (mode == "crash-published" && point == "published")
            || (mode == "crash-indexed" && point == "indexed")
            || (mode == "crash-catalogued" && point == "catalogued"))
        {
            _exit(77);
        }
        if (mode == "crash-write" && point == "write")
        {
            _exit(78);
        }
        if (mode == "write-error" && point == "write")
        {
            throw std::runtime_error("injected_storage_io");
        }
        if (mode == "slow" && point == "write")
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    };
    GstElement* pipeline = nullptr;
    GstElement* sink = nullptr;
    try
    {
        rkrobot::EventRecorder recorder(argv[1], policy, hook);
        wait_started(recorder);
        if (mode == "export" && argc == 4)
        {
            recorder.search("person");
            for (int i = 0; i < 200 && recorder.snapshot()["search_busy"].toBool(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const auto state = recorder.snapshot();
            require(!state["search_busy"].toBool() && state["search_filter"] == "person",
                    "Event query did not complete");
            const auto rows = state["recent"].toArray();
            require(rows.size() == 1, "Expected one matching clip");
            const auto row = rows.first().toObject();
            auto request = recorder.open(row["artifact"].toString().toStdString());
            auto file = request->take();
            for (int i = 0; i < 200 && !file; ++i)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                file = request->take();
            }
            rkrobot::RecordingExporter exporter;
            require(file && file->file && exporter.start(file->file, argv[3]), "Export open failed");
            for (int i = 0; i < 2000 && exporter.snapshot().active; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const auto result = exporter.snapshot();
            require(result.published && result.sha256 == row["sha256"].toString().toStdString(),
                    "Export hash mismatch");
            std::cout << "PASS person query, pinned export, SHA256 bytes=" << result.verified << '\n';
            return 0;
        }
        if (mode == "rejection-reasons")
            recorder.trigger("before-history", "person", 100 * GST_SECOND);
        if (mode == "recover")
        {
            std::cout
                << QJsonDocument(recorder.snapshot()).toJson(QJsonDocument::Compact).constData()
                << '\n';
            return recorder.snapshot().value("phase") == "Error" ? 1 : 0;
        }
        GError* error = nullptr;
        const std::string graph =
            argc >= 4
                ? "filesrc name=fixture ! h265parse config-interval=-1 ! "
                  "video/x-h265,stream-format=byte-stream,alignment=au ! appsink name=encoded "
                  "sync=false async=false max-buffers=4 drop=false"
                : "videotestsrc num-buffers=370 pattern=snow ! "
                  "video/x-raw,format=I420,width=640,height=360,framerate=10/1 ! "
                  "x265enc tune=zerolatency speed-preset=ultrafast bitrate=2000 key-int-max=10 "
                  "! h265parse config-interval=-1 ! "
                  "video/x-h265,stream-format=byte-stream,alignment=au "
                  "! appsink name=encoded sync=false async=false max-buffers=4 drop=false";
        pipeline = gst_parse_launch(graph.c_str(), &error);
        require(pipeline && !error, "Cannot build synthetic H265 fixture");
        if (argc >= 4)
        {
            auto* fixture = gst_bin_get_by_name(GST_BIN(pipeline), "fixture");
            g_object_set(fixture, "location", argv[3], nullptr);
            gst_object_unref(fixture);
        }
        sink = gst_bin_get_by_name(GST_BIN(pipeline), "encoded");
        require(gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "Synthetic H265 pipeline failed");
        std::uint64_t origin = 0, frames = 0, maximum_push_us = 0;
        while (auto* sample = gst_app_sink_pull_sample(GST_APP_SINK(sink)))
        {
            auto* buffer = gst_sample_get_buffer(sample);
            if (!frames)
            {
                // x265 may use a large PTS offset. Normalize only the fixture;
                // product timestamps keep the real shared encoder base.
                origin = GST_BUFFER_PTS(buffer);
            }
            auto* copy = gst_buffer_copy(buffer);
            GST_BUFFER_PTS(copy) -= origin;
            if (GST_BUFFER_DTS_IS_VALID(copy))
            {
                GST_BUFFER_DTS(copy) -= origin;
            }
            if (argc >= 4)
            {
                GST_BUFFER_PTS(copy) = GST_BUFFER_DTS(copy) = frames * GST_SECOND / 10;
                GST_BUFFER_DURATION(copy) = GST_SECOND / 10;
            }
            const auto began = std::chrono::steady_clock::now();
            recorder.push(copy, 100 * GST_SECOND);
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - began)
                                .count();
            maximum_push_us = std::max(maximum_push_us, std::uint64_t(us));
            const auto time = 100 * GST_SECOND + GST_BUFFER_PTS(copy);
            if (short_test)
            {
                const bool brief = (frames >= 80 && frames < 83)
                    || (recover_quota && frames >= 160 && frames < 163);
                const bool isolated = frames == 150 || frames == 156;
                const auto* box = brief ? &sequence[frames >= 160 ? frames - 160 : frames - 80] : nullptr;
                recorder.observe(brief || isolated, false, time, isolated ? &sequence[0] : box);
                if (recover_quota && frames == 82)
                {
                    for (int i = 0; i < 200 && !recorder.snapshot().value("storage_waiting").toBool(); ++i)
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    require(recorder.snapshot().value("storage_waiting").toBool(), "Quota refusal missing");
                    recorder.trigger("during-storage-wait", "person", time);
                    require(recorder.snapshot().value("storage_deferred_triggers").toInt() == 1,
                            "Storage wait trigger not accounted");
                    std::filesystem::remove(quota_fixture);
                }
            }
            else if (frames == 80)
            {
                if (mode == "rejection-reasons")
                {
                    recorder.trigger("too-old", "person", time - 3 * GST_SECOND);
                    recorder.trigger("too-new", "person", time + 2 * GST_SECOND);
                }
                recorder.trigger("person-1", "person", time);
            }
            if (!short_test && frames == 100)
            {
                recorder.trigger("motion-1", "motion", time);
            }
            if (!short_test && frames == 110)
            {
                recorder.trigger("person-1", "person", 108 * GST_SECOND);
            }
            gst_buffer_unref(copy);
            gst_sample_unref(sample);
            ++frames;
        }
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(sink);
        sink = nullptr;
        gst_object_unref(pipeline);
        pipeline = nullptr;
        for (unsigned attempt = 0; attempt < 200; ++attempt)
        {
            const auto state = recorder.snapshot();
            if (state.value("completed").toInt() || state.value("phase") == "Error")
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        auto state = recorder.snapshot();
        state["fixture_frames"] = qint64(frames);
        state["maximum_push_us"] = qint64(maximum_push_us);
        std::cout << QJsonDocument(state).toJson(QJsonDocument::Compact).constData() << '\n';
        if (recover_quota)
            return state.value("storage_rejections").toInt() == 1
                && state.value("storage_deferred_triggers").toInt() == 1
                && !state.value("storage_waiting").toBool()
                && state.value("completed").toInt() == 1 && state.value("error").toString().isEmpty() ? 0 : 1;
        if (short_test)
        {
            const int expected = policy.fast_person_confirmation && mode != "short-alternate" ? 1 : 0;
            return state.value("accepted").toInt() == expected
                && state.value("completed").toInt() == expected
                && state.value("error").toString().isEmpty() ? 0 : 1;
        }
        if (mode == "rejection-reasons")
        {
            const auto reasons = state.value("missed_reasons").toObject();
            require(reasons.value("no_encoded_history").toInt() == 1, "Missing history reason");
            require(reasons.value("timestamp_mismatch").toInt() == 2, "Missing timestamp reason");
            require(state.value("missed").toInt() == 3, "Rejection total changed");
            require(state.value("completed").toInt() == 1, "Valid recording failed");
            return 0;
        }
        if (mode == "normal")
        {
            return state.value("completed").toInt() == 1 && state.value("accepted").toInt() == 2
                           && state.value("duplicates").toInt() == 1
                           && state.value("merged").toInt() == 1
                       ? 0
                       : 1;
        }
        if (mode == "quota" || mode == "reserve" || mode == "slow" || mode == "write-error")
        {
            return state.value("phase") == "Error" && state.value("completed").toInt() == 0 ? 0 : 1;
        }
        return 1;
    }
    catch (const std::exception& error)
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (sink)
        {
            gst_object_unref(sink);
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
