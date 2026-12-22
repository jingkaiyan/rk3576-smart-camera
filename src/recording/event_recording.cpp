#include "thread_policy.hpp"
#include "event_recording.hpp"
#include "object_detection.hpp"
#include <QDateTime>
#include <QJsonArray>
#include <QUuid>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

namespace rkrobot
{
namespace
{
constexpr std::uint64_t second = GST_SECOND;

bool overlaps_previous_person(const Detection& a, const Detection& b)
{
    const float width = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
    const float height = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
    if (width <= 0 || height <= 0)
        return false;
    const float intersection = width * height;
    return intersection >= 0.3f * (a.width * a.height + b.width * b.height - intersection);
}

struct Frame
{
    std::vector<unsigned char> bytes;
    std::uint64_t pts{}, dts{GST_CLOCK_TIME_NONE}, duration{};
    bool keyframe{};
};

using FramePtr = std::shared_ptr<const Frame>;

// The parser repeats parameter sets before each IDR in the same Annex B AU.
// A CRA alone cannot guarantee independently decodable leading pictures.
bool decodable_keyframe(const std::vector<unsigned char>& bytes, bool hevc)
{
    bool vps = false, sps = false, pps = false;
    for (size_t i = 2; i + 1 < bytes.size(); ++i)
    {
        if (bytes[i] != 1 || bytes[i-1] || bytes[i-2])
            continue;
        const auto header = bytes[++i];
        if (header & 0x80)
            return false;
        if (hevc)
        {
            if (i + 2 >= bytes.size() || !(bytes[i+1] & 7))
                return false;
            const auto type = (header >> 1) & 63;
            if (type == 32) vps = true;
            if (type == 33) sps = true;
            if (type == 34) pps = true;
            if (type <= 31)
                return (type == 19 || type == 20) && vps && sps && pps;
        }

    }
    return false;
}

void check_bus(GstElement* pipeline)
{
    auto* bus = gst_element_get_bus(pipeline);
    auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    if (!message)
    {
        return;
    }
    GError* error = nullptr;
    gst_message_parse_error(message, &error, nullptr);
    const std::string reason = error ? error->message : "event_mux_error";
    g_clear_error(&error);
    gst_message_unref(message);
    throw std::runtime_error(reason);
}
} // namespace

struct EventRecorder::Impl
{
    struct Job
    {
        std::string artifact;
        std::uint64_t first_pts{}, first_event{}, trigger_ns{}, deadline{}, last_pts{}, last_end{};
        QJsonArray events;
        bool maximum_reached{};
    };

    struct Item
    {
        std::shared_ptr<Job> job;
        FramePtr frame; // Null terminates this clip after all preceding frames.
    };

    struct Observation
    {
        std::uint64_t last{}, candidate{}, last_positive{}, episode{}, part{};
        bool confirmed{};
        bool confirmed_early{};
        unsigned strong_streak{};
        std::uint64_t fast_confirmations{};
        std::uint64_t observations{}, positive_observations{}, strong_observations{};
        unsigned peak_strong_streak{};
        Detection previous_person{};
    };

    std::string directory, epoch;
    EventRecordingPolicy policy;
    EventStoreHook hook;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::thread worker;
    std::deque<FramePtr> ring;
    std::deque<Item> queue;
    std::deque<std::string> seen;
    std::shared_ptr<Job> active;
    Observation person, motion;
    std::uint64_t ring_bytes{}, queue_bytes{}, peak_queue_bytes{}, latest{}, jobs{}, serial{};
    std::uint64_t accepted{}, duplicates{}, missed{}, completed{}, merged{}, invalid{},
        interrupted{}, failed_jobs{};
    unsigned recovered{};
    std::uint64_t no_history{}, timestamp_mismatch{}, event_limit{}, job_limit{}, writer_backpressure{};
    std::uint64_t storage_rejections{}, storage_deferred_triggers{}, next_storage_attempt{};
    bool closing{}, failed{};
    std::string error, phase{"Starting"};
    QJsonArray recent;
    QJsonObject inventory;
    std::deque<std::pair<std::string, std::shared_ptr<RecordingOpenRequest>>> opens;
    bool refresh_pending{};

    struct Selection
    {
        std::string kind, after;
        std::int64_t from_ms{}, to_ms{};
        std::uint64_t revision{};
    } selection;

    QJsonObject search_state;
    bool search_busy{};

    Impl(std::string path, EventRecordingPolicy config, EventStoreHook faults)
        : directory(std::move(path)),
          epoch(QUuid::createUuid().toString(QUuid::Id128).toStdString()),
          policy(config),
          hook(std::move(faults))
    {
        if (policy.pre_seconds > 30 || !policy.post_seconds || policy.post_seconds > 120
            || policy.max_seconds <= policy.pre_seconds + policy.post_seconds
            || policy.max_seconds > 300 || policy.ring_bytes < 1024 * 1024
            || policy.queue_bytes < policy.ring_bytes || policy.queue_bytes > 128ull * 1024 * 1024)
        {
            throw std::invalid_argument("Invalid event recording bounds");
        }
        validate_recording_storage(policy.storage);
    }

    void fail_locked(const std::string& reason)
    {
        // Keep the first cause; cancellation during teardown is only a consequence.
        if (!failed)
        {
            failed = true;
            error = reason;
        }
        phase = "Error";
        active.reset();
        queue.clear();
        queue_bytes = 0;
        changed.notify_all();
    }

    void enqueue(const std::shared_ptr<Job>& job, const FramePtr& frame)
    {
        if (queue.size() >= 4096
            || (frame && frame->bytes.size() > policy.queue_bytes - queue_bytes))
        {
            ++missed;
            ++writer_backpressure;
            fail_locked("event_writer_backpressure");
            return;
        }
        queue.push_back({job, frame});
        if (frame)
        {
            queue_bytes += frame->bytes.size();
            peak_queue_bytes = std::max(peak_queue_bytes, queue_bytes);
        }
        changed.notify_one();
    }

    void trim_ring()
    {
        // trigger_locked accepts observations up to two seconds behind the encoder.
        const auto history = (policy.pre_seconds + 2) * second;
        const auto cutoff = latest > history ? latest - history : 0;
        auto next = ring.end();
        for (auto it = ring.begin(); it != ring.end(); ++it)
        {
            if ((*it)->keyframe && (*it)->pts <= cutoff)
            {
                next = it;
            }
        }
        while (next != ring.end() && ring.begin() != next)
        {
            ring_bytes -= ring.front()->bytes.size();
            ring.pop_front();
        }
        while (!ring.empty() && (ring_bytes > policy.ring_bytes || ring.size() > 2000))
        {
            ring_bytes -= ring.front()->bytes.size();
            ring.pop_front();
        }
        while (!ring.empty() && !ring.front()->keyframe)
        {
            ring_bytes -= ring.front()->bytes.size();
            ring.pop_front();
        }
    }

    void trigger_locked(std::string key, const std::string& kind, std::uint64_t occurred,
                        const char* rule, std::uint64_t observation_ns = 0)
    {
        if (closing || failed)
        {
            return;
        }
        if (latest < next_storage_attempt)
        {
            ++storage_deferred_triggers;
            return;
        }
        if (key.empty() || key.size() > 128
            || (kind != "person" && kind != "motion" && kind != "manual"))
        {
            ++invalid;
            return;
        }
        if (std::find(seen.begin(), seen.end(), key) != seen.end())
        {
            ++duplicates;
            return;
        }
        if (ring.empty())
        {
            ++missed;
            ++no_history;
            return;
        }
        if (occurred > latest + second || latest > occurred + 2 * second)
        {
            ++missed;
            ++timestamp_mismatch;
            return;
        }
        if (active && active->events.size() >= 64)
        {
            ++missed;
            ++event_limit;
            return;
        }
        if (!active)
        {
            if (jobs >= 2)
            {
                ++missed;
                ++job_limit;
                return;
            }
            active = std::make_shared<Job>();
            active->artifact = "recording-event-" + epoch + "-" + std::to_string(++serial) + ".mp4";
            const auto pre = policy.pre_seconds * second;
            const auto cutoff = occurred > pre ? occurred - pre : 0;
            auto first = ring.begin();
            for (auto it = first; it != ring.end() && (*it)->pts <= cutoff; ++it)
                if ((*it)->keyframe)
                    first = it;
            active->first_pts = (*first)->pts;
            active->first_event = occurred;
            active->trigger_ns = gst_util_get_timestamp();
            ++jobs;
            for (auto it = first; it != ring.end(); ++it)
            {
                enqueue(active, *it);
                if (failed)
                {
                    break;
                }
            }
            if (failed)
            {
                return;
            }
        }
        else
        {
            ++merged;
        }
        seen.push_back(key);
        if (seen.size() > 128)
        {
            seen.pop_front();
        }
        ++accepted;
        active->deadline = std::max(active->deadline, occurred + policy.post_seconds * second);
        QJsonObject event{{"key", QString::fromStdString(key)},
                        {"kind", QString::fromStdString(kind)},
                        {"occurred_ns", QString::number(occurred)},
                        {"trigger_ns", QString::number(gst_util_get_timestamp())},
                        {"trigger_utc_ms", QString::number(QDateTime::currentMSecsSinceEpoch())},
                        {"trigger_rule", QString::fromLatin1(rule)}};
        if (observation_ns)
            event["decision_input_ns"] = QString::number(observation_ns);
        active->events.append(event);
        active->last_pts = ring.back()->pts;
        active->last_end = ring.back()->pts + ring.back()->duration;
        phase = "Recording";
    }

    void observe_locked(Observation& state, const char* kind, bool positive, std::uint64_t input, const Detection* strong = nullptr)
    {
        if (!input || input <= state.last)
        {
            return;
        }
        if (state.last && input > state.last + 800 * GST_MSECOND)
        {
            state.candidate = 0;
            state.confirmed = false;
        }
        const bool fresh = state.last && input - state.last <= 120 * GST_MSECOND;
        if (!positive || !strong || !fresh || !overlaps_previous_person(state.previous_person, *strong))
        {
            state.strong_streak = 0;
        }
        if (positive && strong)
        {
            state.previous_person = *strong;
            state.strong_streak = std::min(3u, state.strong_streak + 1);
        }
        ++state.observations;
        if (positive)
            ++state.positive_observations;
        if (positive && strong)
            ++state.strong_observations;
        state.peak_strong_streak = std::max(state.peak_strong_streak, state.strong_streak);
        state.last = input;
        if (!positive)
        {
            if (!state.confirmed || input > state.last_positive + 800 * GST_MSECOND)
            {
                state.candidate = 0;
                state.confirmed = false;
            }
            return;
        }
        state.last_positive = input;
        if (!state.candidate)
        {
            state.candidate = input;
        }
        if (!state.confirmed && (state.strong_streak >= 3 || input >= state.candidate + 500 * GST_MSECOND))
        {
            state.confirmed_early = state.strong_streak >= 3 && input - state.candidate < 500 * GST_MSECOND;
            if (state.confirmed_early)
                ++state.fast_confirmations;
            state.confirmed = true;
            ++state.episode;
            state.part = 0;
        }
        if (!state.confirmed)
        {
            return;
        }
        if (!active || state.part == 0)
        {
            const auto key = std::string(kind) + "-" + std::to_string(state.episode) + "-"
                             + std::to_string(++state.part);
            const char* rule = state.confirmed_early ? "fast_person" : "sustained";
            if (state.part > 1)
                rule = "continuation";
            trigger_locked(key, kind, state.part == 1 ? state.candidate : input, rule, input);
        }
        if (active)
        {
            active->deadline = std::max(active->deadline, input + policy.post_seconds * second);
        }
    }

    bool cancelled()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return closing || failed;
    }

    GstElement* open_mux(EventClipStore& store, const Job& job)
    {
        store.begin(job.artifact);
        GError* error = nullptr;
        const std::string video = "h265parse ! video/x-h265,stream-format=hvc1,alignment=au ";
        auto* pipeline = gst_parse_launch(
            ("appsrc name=event_input is-live=false format=time block=false "
             "max-bytes=2097152 ! " + video +
             "! mp4mux ! fdsink name=event_file sync=false async=false").c_str(), &error);
        if (!pipeline || error)
        {
            const std::string reason = error ? error->message : "event_mux_unavailable";
            g_clear_error(&error);
            if (pipeline)
            {
                gst_object_unref(pipeline);
            }
            throw std::runtime_error(reason);
        }
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "event_file");
        g_object_set(sink, "fd", store.file(), nullptr);
        store.attach(sink);
        gst_object_unref(sink);
        auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "event_input");
        auto* caps = gst_caps_from_string("video/x-h265,stream-format=byte-stream,alignment=au");
        gst_app_src_set_caps(GST_APP_SRC(source), caps);
        gst_caps_unref(caps);
        gst_object_unref(source);
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
            throw std::runtime_error("event_mux_start");
        }
        return pipeline;
    }

    void feed(GstElement* pipeline, GstElement* source, const FramePtr& owned, std::uint64_t first)
    {
        for (;;)
        {
            check_bus(pipeline);
            if (cancelled())
            {
                throw std::runtime_error("event_interrupted");
            }
            guint64 bytes = 0;
            g_object_get(source, "current-level-bytes", &bytes, nullptr);
            if (bytes < 2 * 1024 * 1024)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        // Keep the immutable compressed frame alive until the muxer releases it.
        const auto& frame = *owned;
        auto* buffer = gst_buffer_new_wrapped_full(
            GST_MEMORY_FLAG_READONLY, const_cast<unsigned char*>(frame.bytes.data()),
            frame.bytes.size(), 0, frame.bytes.size(), new FramePtr(owned),
            [](gpointer ref) { delete static_cast<FramePtr*>(ref); });
        GST_BUFFER_PTS(buffer) = frame.pts - first;
        GST_BUFFER_DTS(buffer) = frame.dts != GST_CLOCK_TIME_NONE && frame.dts >= first
                                     ? frame.dts - first
                                     : GST_CLOCK_TIME_NONE;
        GST_BUFFER_DURATION(buffer) = frame.duration;
        if (!frame.keyframe)
        {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
        }
        if (gst_app_src_push_buffer(GST_APP_SRC(source), buffer) != GST_FLOW_OK)
        {
            throw std::runtime_error("event_mux_input");
        }
    }

    void finish(GstElement* pipeline, GstElement* source)
    {
        gst_app_src_end_of_stream(GST_APP_SRC(source));
        auto* bus = gst_element_get_bus(pipeline);
        GstMessage* message = nullptr;
        for (unsigned attempt = 0; attempt < 100 && !cancelled(); ++attempt)
        {
            message = gst_bus_timed_pop_filtered(
                bus, 100 * GST_MSECOND, GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
            if (message)
            {
                break;
            }
        }
        gst_object_unref(bus);
        const bool complete = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        std::string failure = "event_mux_drain";
        if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            GError* error = nullptr;
            gst_message_parse_error(message, &error, nullptr);
            if (error)
            {
                failure = error->message;
            }
            g_clear_error(&error);
        }
        if (message)
        {
            gst_message_unref(message);
        }
        if (!complete)
        {
            check_bus(pipeline);
            throw std::runtime_error(failure);
        }
    }

    void run()
    {
        GstElement* pipeline = nullptr;
        GstElement* source = nullptr;
        std::unique_ptr<EventClipStore> store;
        try
        {
            store = std::make_unique<EventClipStore>(directory, policy.storage, hook, policy.keep_files);
            const auto initial_view = store->search({}, 0, 0);
            const auto initial = initial_view.value("recent").toArray();
            const auto initial_inventory = store->inventory();
            {
                std::lock_guard<std::mutex> lock(mutex);
                recent = initial;
                search_state = initial_view;
                inventory = initial_inventory;
                recovered = store->recovered();
                phase = active ? "Recording" : "Buffering";
            }
            for (;;)
            {
                Item item;
                std::pair<std::string, std::shared_ptr<RecordingOpenRequest>> opening;
                bool refreshing = false;
                Selection requested;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    changed.wait(lock,
                                 [&]
                                 {
                                     return closing || failed || !queue.empty() || !opens.empty()
                                            || refresh_pending;
                                 });
                    if (closing || failed)
                    {
                        break;
                    }
                    if (!opens.empty())
                    {
                        opening = opens.front();
                        opens.pop_front();
                    }
                    else if (refresh_pending)
                    {
                        refreshing = true;
                        refresh_pending = false;
                        search_busy = true;
                        requested = selection;
                    }
                    else
                    {
                        item = queue.front();
                        queue.pop_front();
                        if (item.frame)
                        {
                            queue_bytes -= item.frame->bytes.size();
                        }
                    }
                }
                if (opening.second)
                {
                    try
                    {
                        opening.second->complete({store->open_committed(opening.first), {}});
                    }
                    catch (const std::exception& error)
                    {
                        opening.second->complete({{}, error.what()});
                    }
                    continue;
                }
                if (refreshing)
                {
                    const auto view = store->search(
                        requested.kind, requested.from_ms, requested.to_ms, requested.after);
                    const auto counts = store->inventory();
                    std::lock_guard<std::mutex> lock(mutex);
                    if (requested.revision == selection.revision)
                    {
                        recent = view.value("recent").toArray();
                        search_state = view;
                        inventory = counts;
                    }
                    search_busy = false;
                    continue;
                }
                if (item.frame)
                {
                    if (!pipeline)
                    {
                        try
                        {
                            pipeline = open_mux(*store, *item.job);
                            std::lock_guard<std::mutex> lock(mutex);
                            next_storage_attempt = 0;
                        }
                        catch (const EventRetentionFull&)
                        {
                            const auto view = store->search({}, 0, 0);
                            const auto counts = store->inventory();
                            std::lock_guard<std::mutex> lock(mutex);
                            ++storage_rejections;
                            ++failed_jobs;
                            --jobs;
                            next_storage_attempt = latest + 5 * second;
                            if (active == item.job)
                                active.reset();
                            for (auto it = queue.begin(); it != queue.end();)
                            {
                                if (it->job != item.job)
                                {
                                    ++it;
                                    continue;
                                }
                                if (it->frame)
                                    queue_bytes -= it->frame->bytes.size();
                                it = queue.erase(it);
                            }
                            ++selection.revision;
                            selection.after.clear();
                            refresh_pending = true;
                            recent = view.value("recent").toArray();
                            inventory = counts;
                            phase = active ? "Recording" : "Buffering";
                            continue;
                        }
                        source = gst_bin_get_by_name(GST_BIN(pipeline), "event_input");
                    }
                    feed(pipeline, source, item.frame, item.job->first_pts);
                }
                else
                {
                    finish(pipeline, source);
                    gst_element_set_state(pipeline, GST_STATE_NULL);
                    gst_object_unref(source);
                    source = nullptr;
                    gst_object_unref(pipeline);
                    pipeline = nullptr;
                    QJsonObject metadata;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        const auto& job = *item.job;
                        metadata = {{"schema", 1},
                                    {"events", job.events},
                                    {"start_ns", QString::number(job.first_pts)},
                                    {"end_ns", QString::number(job.last_end)},
                                    {"first_occurred_ns", QString::number(job.first_event)},
                                    {"requested_pre_ms", int(policy.pre_seconds * 1000)},
                                    {"actual_pre_ms",
                                     double(job.first_event > job.first_pts
                                                ? job.first_event - job.first_pts
                                                : 0)
                                         / GST_MSECOND},
                                    {"post_seconds", int(policy.post_seconds)},
                                    {"maximum_duration_reached", job.maximum_reached},
                                    {"video_codec", policy.hevc ? "h265" : "unsupported"},
                                    {"microphone", false},
                                    {"time_scope",
                                     "occurrence is the first qualifying capture observation; not "
                                     "optical ground truth"}};
                    }
                    store->commit(metadata);
                    Selection current;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        current = selection;
                    }
                    const auto view =
                        store->search(current.kind, current.from_ms, current.to_ms, current.after);
                    const auto counts = store->inventory();
                    std::lock_guard<std::mutex> lock(mutex);
                    if (current.revision == selection.revision)
                    {
                        recent = view.value("recent").toArray();
                        search_state = view;
                        inventory = counts;
                    }
                    ++completed;
                    --jobs;
                    if (!active)
                    {
                        phase = "Buffering";
                    }
                }
            }
        }
        catch (const std::exception& reason)
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (closing && !failed)
            {
                phase = "Closed";
            }
            else
            {
                fail_locked(reason.what());
            }
        }
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            if (source)
            {
                gst_object_unref(source);
            }
            gst_object_unref(pipeline);
        }
        if (store)
        {
            store->abort();
        }
        std::lock_guard<std::mutex> lock(mutex);
        if (failed)
        {
            failed_jobs += jobs;
            jobs = 0;
            active.reset();
        }
        for (auto& request : opens)
        {
            request.second->complete({{}, "event_catalog_closed"});
        }
        opens.clear();
    }
};

EventRecorder::EventRecorder(std::string directory,
                             EventRecordingPolicy policy,
                             EventStoreHook hook)
    : impl_(std::make_unique<Impl>(std::move(directory), policy, std::move(hook)))
{
    impl_->worker = std::thread(
        [this]
        {
            threads::apply(threads::Role::Storage);
            impl_->run();
        });
}

EventRecorder::~EventRecorder()
{
    close();
}

void EventRecorder::push(GstBuffer* encoded, std::uint64_t origin) noexcept
{
    try
    {
        const auto size = gst_buffer_get_size(encoded);
        if (!GST_BUFFER_PTS_IS_VALID(encoded) || !origin || !size || size > 2 * 1024 * 1024
            || GST_BUFFER_PTS(encoded) >= GST_CLOCK_TIME_NONE - origin)
        {
            throw std::runtime_error("event_invalid_access_unit");
        }
        auto frame = std::make_shared<Frame>();
        frame->bytes.resize(size);
        if (gst_buffer_extract(encoded, 0, frame->bytes.data(), size) != size)
        {
            throw std::runtime_error("event_access_unit_copy");
        }
        frame->pts = origin + GST_BUFFER_PTS(encoded);
        frame->dts = GST_BUFFER_DTS_IS_VALID(encoded) ? origin + GST_BUFFER_DTS(encoded)
                                                      : GST_CLOCK_TIME_NONE;
        frame->duration =
            GST_BUFFER_DURATION_IS_VALID(encoded) ? GST_BUFFER_DURATION(encoded) : GST_SECOND / 60;
        frame->keyframe = !GST_BUFFER_FLAG_IS_SET(encoded, GST_BUFFER_FLAG_DELTA_UNIT)
                          && decodable_keyframe(frame->bytes, impl_->policy.hevc);
        auto& state = *impl_;
        std::lock_guard<std::mutex> lock(state.mutex);
        if (state.closing || state.failed)
        {
            return;
        }
        if (state.latest && frame->pts <= state.latest)
        {
            ++state.invalid;
            state.fail_locked("event_nonmonotonic_input");
            return;
        }
        state.latest = frame->pts;
        state.ring.push_back(frame);
        state.ring_bytes += size;
        state.trim_ring();
        if (state.active)
        {
            auto job = state.active;
            state.enqueue(job, frame);
            if (state.failed)
            {
                return;
            }
            job->last_pts = frame->pts;
            job->last_end = frame->pts + frame->duration;
            const auto maximum = job->first_pts + state.policy.max_seconds * second;
            if (frame->pts >= std::min(job->deadline, maximum))
            {
                job->maximum_reached = maximum <= job->deadline;
                state.enqueue(job, {});
                state.active.reset();
                state.phase = "Saving";
            }
        }
    }
    catch (const std::exception& error)
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->fail_locked(error.what());
    }
}

void EventRecorder::trigger(std::string key, std::string kind, std::uint64_t occurred_ns)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->trigger_locked(std::move(key), kind, occurred_ns, "explicit");
}

void EventRecorder::observe(bool person, bool motion, std::uint64_t input_ns, const Detection* strong_person)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->observe_locked(impl_->person, "person", person && impl_->policy.record_person, input_ns,
                          impl_->policy.fast_person_confirmation ? strong_person : nullptr);
    impl_->observe_locked(impl_->motion, "motion", motion && impl_->policy.record_motion, input_ns);
}

QJsonObject EventRecorder::snapshot() const
{
    const auto& state = *impl_;
    std::lock_guard<std::mutex> lock(state.mutex);
    return {{"phase", QString::fromStdString(state.phase)},
            {"video_codec", state.policy.hevc ? "h265" : "unsupported"},
            {"error", QString::fromStdString(state.error)},
            {"storage_rejections", qint64(state.storage_rejections)},
            {"storage_waiting", state.next_storage_attempt != 0},
            {"storage_deferred_triggers", qint64(state.storage_deferred_triggers)},
            {"pre_seconds", int(state.policy.pre_seconds)},
            {"post_seconds", int(state.policy.post_seconds)},
            {"record_person", state.policy.record_person},
            {"record_motion", state.policy.record_motion},
            {"person_observations", qint64(state.person.observations)},
            {"positive_person_observations", qint64(state.person.positive_observations)},
            {"strong_person_observations", qint64(state.person.strong_observations)},
            {"peak_person_streak", int(state.person.peak_strong_streak)},
            {"fast_person_enabled", state.policy.fast_person_confirmation},
            {"fast_person_confirmations", qint64(state.person.fast_confirmations)},
            {"interrupted", qint64(state.interrupted)},
            {"failed_jobs", qint64(state.failed_jobs)},
            {"ring_bytes", qint64(state.ring_bytes)},
            {"ring_limit_bytes", qint64(state.policy.ring_bytes)},
            {"queue_bytes", qint64(state.queue_bytes)},
            {"queue_limit_bytes", qint64(state.policy.queue_bytes)},
            {"queue_peak_bytes", qint64(state.peak_queue_bytes)},
            {"accepted", qint64(state.accepted)},
            {"duplicates", qint64(state.duplicates)},
            {"merged", qint64(state.merged)},
            {"missed", qint64(state.missed)},
            {"missed_reasons", QJsonObject{
                {"no_encoded_history", qint64(state.no_history)},
                {"timestamp_mismatch", qint64(state.timestamp_mismatch)},
                {"event_limit", qint64(state.event_limit)},
                {"pending_job_limit", qint64(state.job_limit)},
                {"writer_backpressure", qint64(state.writer_backpressure)}}},
            {"completed", qint64(state.completed)},
            {"invalid", qint64(state.invalid)},
            {"recovered", int(state.recovered)},
            {"pending_jobs", qint64(state.jobs)},
            {"inventory", state.inventory},
            {"recent", state.recent},
            {"next_cursor", state.search_state.value("next_cursor")},
            {"search_filter", QString::fromStdString(state.selection.kind)},
            {"search_busy", state.search_busy || state.refresh_pending},
            {"microphone", false}};
}

void EventRecorder::refresh()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->closing && !impl_->failed)
    {
        impl_->refresh_pending = true;
        impl_->changed.notify_one();
    }
}

void EventRecorder::search(std::string kind, std::int64_t from_ms, std::int64_t to_ms)
{
    if ((kind != "" && kind != "person" && kind != "motion" && kind != "manual") || from_ms < 0
        || to_ms < 0 || (to_ms && from_ms > to_ms))
    {
        throw std::invalid_argument("Invalid event search");
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->selection.kind = std::move(kind);
    impl_->selection.from_ms = from_ms;
    impl_->selection.to_ms = to_ms;
    impl_->selection.after.clear();
    ++impl_->selection.revision;
    impl_->refresh_pending = true;
    impl_->changed.notify_one();
}

bool EventRecorder::next_page()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto cursor = impl_->search_state.value("next_cursor").toString();
    if (impl_->closing || impl_->failed || impl_->refresh_pending || impl_->search_busy
        || cursor.isEmpty())
    {
        return false;
    }
    impl_->selection.after = cursor.toStdString();
    ++impl_->selection.revision;
    impl_->refresh_pending = true;
    impl_->changed.notify_one();
    return true;
}

std::shared_ptr<RecordingOpenRequest> EventRecorder::open(std::string artifact)
{
    auto request = std::make_shared<RecordingOpenRequest>();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->closing || impl_->failed || impl_->opens.size() >= 8)
    {
        request->complete({{}, "event_catalog_unavailable"});
    }
    else
    {
        impl_->opens.emplace_back(std::move(artifact), request);
        impl_->changed.notify_one();
    }
    return request;
}

void EventRecorder::close()
{
    if (!impl_ || !impl_->worker.joinable())
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->closing = true;
        impl_->changed.notify_all();
    }
    impl_->worker.join();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->jobs && !impl_->failed)
    {
        ++impl_->interrupted;
    }
    impl_->jobs = 0;
    impl_->active.reset();
    impl_->queue.clear();
    impl_->ring.clear();
    impl_->ring_bytes = impl_->queue_bytes = 0;
    if (!impl_->failed)
    {
        impl_->phase = "Closed";
    }
}
} // namespace rkrobot
