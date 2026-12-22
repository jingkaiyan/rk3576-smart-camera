#include "shared_video_encoder.hpp"
#include "event_recording.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QProcess>
#include "qt_atomic_display.hpp"
#include "ai_overlay_time.hpp"
#include "gst_queue_observer.hpp"
#include "qt_drm_remote.hpp"
#include "qt_drm_preview.hpp"
#include "gst_preview_resize.hpp"
#include "gst_mpp_backend.hpp"
#include "qt_video_session.hpp"
#include "qt_input_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_audio_playback.hpp"
#include "qt_interaction_controller.hpp"
#include "qt_recording_controller.hpp"
#include "qt_recording_playback.hpp"
#include "qt_recording_export.hpp"
#include "qt_snapshot_controller.hpp"
#include "qt_task_service.hpp"
#include "media_stream.hpp"
#include "network_recovery.hpp"
#include <optional>
#include "shared_video_source.hpp"
#include "detection_worker.hpp"
#include "roi_monitor.hpp"
#include "qt_roi_capture.hpp"
#include "qt_event_log.hpp"
#include "qt_preferences.hpp"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QElapsedTimer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRunnable>
#include <gst/gst.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace rkrobot
{
namespace
{
QJsonValue nullable_number(const std::optional<double>& value)
{
    return value ? QJsonValue(*value) : QJsonValue(QJsonValue::Null);
}

QJsonObject timeline_track_report(const TimelineTrackSnapshot& track)
{
    return {{"samples", static_cast<qint64>(track.samples)},
            {"invalid_pts", static_cast<qint64>(track.invalid_pts)},
            {"regressions", static_cast<qint64>(track.regressions)},
            {"discontinuities", static_cast<qint64>(track.discontinuities)},
            {"window_samples", static_cast<qint64>(track.window_samples)},
            {"window_ms", track.window_ms},
            {"rate_error_ppm", nullable_number(track.rate_error_ppm)}};
}

QJsonObject timeline_report(const MediaTimelineSnapshot& timeline)
{
    return {{"scope", "decoded input delivery; not speaker/display lip sync"},
            {"video", timeline_track_report(timeline.video)},
            {"audio", timeline_track_report(timeline.audio)},
            {"relative_offset_ms", nullable_number(timeline.relative_offset_ms)}};
}

struct FrameCounters
{
    std::atomic<qulonglong> received{0};
};

struct PresentationCounters
{
    std::atomic<bool> active{false};
    std::atomic<qulonglong> swaps{0};
    std::atomic<gint64> last_us{0};
    std::atomic<gint64> longest_gap_us{0};
};

struct StartGate
{
    explicit StartGate(GstElement* value, GstElement* video_sink)
        : pipeline(GST_ELEMENT(gst_object_ref(value))),
          sink(video_sink)
    {
    }

    ~StartGate()
    {
        gst_object_unref(pipeline);
    }

    std::mutex mutex;
    bool cancelled{false};
    std::atomic<bool> failed{false};
    GstElement* pipeline;
    GstElement* sink;
    QString vendor;
    QString renderer;
    QString version;
};

// Qt must provide its display/context before the other GstGL elements start.
// The gate serializes cancellation against this one initialization job.
class StartPreview final : public QRunnable
{
  public:
    explicit StartPreview(std::shared_ptr<StartGate> gate)
        : gate_(std::move(gate))
    {
    }

    void run() override
    {
        std::lock_guard<std::mutex> lock(gate_->mutex);
        if (gate_->cancelled)
        {
            return;
        }
        if (auto* context = QOpenGLContext::currentContext())
        {
            auto* functions = context->functions();
            const auto text = [functions](GLenum name)
            {
                const auto* value = functions->glGetString(name);
                return value ? QString::fromLatin1(reinterpret_cast<const char*>(value))
                             : QString();
            };
            gate_->vendor = text(GL_VENDOR);
            gate_->renderer = text(GL_RENDERER);
            gate_->version = text(GL_VERSION);
        }
        if (gst_element_set_state(gate_->sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE
            || gst_element_set_state(gate_->pipeline, GST_STATE_PLAYING)
                   == GST_STATE_CHANGE_FAILURE)
        {
            gate_->failed = true;
        }
    }

  private:
    std::shared_ptr<StartGate> gate_;
};

GstElement* add_element(GstElement* pipeline, const char* factory, const char* name)
{
    auto* element = gst_element_factory_make(factory, name);
    if (!element)
    {
        throw std::runtime_error(std::string("Missing GStreamer factory: ") + factory);
    }
    if (!gst_bin_add(GST_BIN(pipeline), element))
    {
        gst_object_unref(element);
        throw std::runtime_error(std::string("Cannot add GStreamer element: ") + name);
    }
    return element;
}

GstPadProbeReturn count_frame(GstPad*, GstPadProbeInfo*, gpointer data)
{
    const auto& counters = *static_cast<std::shared_ptr<FrameCounters>*>(data);
    ++counters->received;
    return GST_PAD_PROBE_OK;
}
// In managed deployments Qt is a replaceable metadata subscriber.
bool managedPanel(){ return qEnvironmentVariableIsSet("K7_REMOTE_AI"); }
const QString armPath=QStringLiteral("/data/device/event-armed.json");
QJsonObject monitorJson(const QString& path){
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly))return {};
    return QJsonDocument::fromJson(file.read(65536)).object();
}
class PanelDetection : public DetectionWorker {
    bool subscribed=false;
    static std::vector<Detection> unpack(const QJsonArray& list){
        std::vector<Detection> boxes;
        for(const auto& item:list){
            auto r=item.toArray();
            if(r.size()>=4)
                boxes.push_back({float(r[0].toDouble()),float(r[1].toDouble()),float(r[2].toDouble()),
                                 float(r[3].toDouble()),r.size()>4?float(r[4].toDouble()):1.f,0});
        }
        return boxes;
    }
    QJsonObject latest() const{
        auto packet=monitorJson(QStringLiteral("/run/rk3576-monitor/people.json"));
        const auto now=gst_util_get_timestamp();
        auto stamp=packet["time"].toString().toULongLong();
        if(!stamp||stamp>now||now-stamp>250*GST_MSECOND)return {};
        return packet;
    }
  public:
    void start(const std::shared_ptr<SharedVideoSource>& source,const std::string& model,
               DetectionCores cores,bool rga,std::optional<unsigned> rate){
        if(managedPanel() && source->camera()){subscribed=true;return;}
        DetectionWorker::start(source,model,cores,rga,rate);
    }
    void stop(){subscribed=false;DetectionWorker::stop();}
    void set_rate_limit(unsigned n){if(!subscribed)DetectionWorker::set_rate_limit(n);}
    unsigned rate_limit() const{return subscribed?unsigned(latest()["rate"].toInt(30)):DetectionWorker::rate_limit();}
    DetectionSnapshot snapshot() const{
        if(!subscribed)return DetectionWorker::snapshot();
        auto p=latest();
        DetectionSnapshot d;
        d.active=true;
        d.ready=d.usable=p["ready"].toBool();
        d.frames=p["frame"].toDouble();
        d.input_ns=p["input"].toString().toULongLong();
        d.input_size=p["size"].toInt(384);
        d.inference_ms=p["inference"].toDouble();
        d.frame_age_ms=p["age"].toDouble();
        d.rga=d.selfpath=p["directDma"].toBool();
        d.preprocess_ms=p["preprocess"].toDouble();
        if(d.usable){
            d.boxes=unpack(p["raw"].toArray());
            d.motion.ready=p["motion"].toBool();
            d.motion.input_ns=d.input_ns;
            d.motion.changed_fraction=p["fraction"].toDouble();
            d.motion.regions=unpack(p["regions"].toArray());
        }
        return d;
    }
    std::vector<Detection> display_boxes(std::uint64_t stamp)const{
        if(!subscribed)return DetectionWorker::display_boxes(stamp);
        const auto p=latest();
        if(!p["ready"].toBool())return {};
        const auto input = p["input"].toString().toULongLong();
        const auto step = overlay_step60(input, stamp);
        if (step < 0) return {};
        const auto forecast = p["forecast60"].toArray();
        if (step && step <= forecast.size()) return unpack(forecast.at(step-1).toArray());
        return unpack(p["people"].toArray());
    }
};
} // namespace

struct QtVideoSession::Impl
{
    QString source;
    std::unique_ptr<QtInputController> input;
    std::unique_ptr<QtPublishController> publisher;
    std::unique_ptr<QtAudioPlayback> audio;
    std::unique_ptr<QtInteractionController> interaction;
    std::unique_ptr<QtTaskService> tasks;
    std::optional<StreamOptions> network;
    NetworkRecovery network_recovery;
    QString network_failure;
    QString phase{"Idle"};
    QString detail;
    QString last_error;
    QString video_caps;
    QString vendor;
    QString renderer;
    QString version;
    QQuickWindow* window{nullptr};
    QQuickItem* item{nullptr};
    QQuickItem* geometry{nullptr};
    GstElement* sink{nullptr};
    GstQueueObserver queue_observer;
    GstElement* rate{nullptr};
    GstElement* pipeline{nullptr};
    GstBus* bus{nullptr};
    std::shared_ptr<StartGate> gate;
    std::shared_ptr<FrameCounters> frames{std::make_shared<FrameCounters>()};
    QString boot_switch_notice;
    bool switching_boot = false;
    QElapsedTimer started;
    QElapsedTimer progress;
    QElapsedTimer rate_timer;
    QElapsedTimer ui_notify_timer;
    unsigned resource_counter_notify_ms{500};
    qulonglong last_frames{0};
    qulonglong rate_frames{0};
    qulonglong rendered{0};
    qulonglong dropped{0};
    qulonglong rate_dropped{0}, rate_duplicated{0};
    double fps{0};
    int rotation{0};
    int errors{0};
    bool mirrored{false};
    bool ever_playing{false};
    std::shared_ptr<SharedVideoSource> shared_video;
    SharedVideoSnapshot last_shared;
    std::string camera_profile_name{"1080p"};
    unsigned preview_rate_limit{30};
    GstElement* preview_resize{};
    bool drm{qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "drm"};
    bool automatic_display{RKROBOT_UI_K7
                           && qEnvironmentVariable("RKROBOT_PREVIEW_BACKEND") == "auto"};
    bool render_effects{false};
    QtDrmPreview drm_preview;
    QtDrmRemote remote;
    guint64 rga_dma_frames{}, preview_cpu_map_attempts{}, rga_total_us{};
    SrtTiming network_timing{SrtTiming::RecoverFromPcr};
    unsigned source_instances{0};
    std::unique_ptr<QtRecordingController> recording;
    std::shared_ptr<EventRecorder> events;
    std::shared_ptr<SharedVideoEncoder> event_encoder;
    std::shared_ptr<void> event_subscription;
    bool event_enabled{};
    bool event_mode_ready{};
    EventRecordingPolicy event_policy;
    EventStoreHook event_store_hook;
    QString event_directory{QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../qt-recordings/events")};
    QString event_notice;
    QJsonObject event_last;
    qint64 event_poll_ms{};
    std::unique_ptr<QtSnapshotController> snapshot;
    std::unique_ptr<QtRoiCapture> roi_capture;
    bool camera_format_restored{true};
    PanelDetection detection;
    RoiMonitor roi;
    std::unique_ptr<QtEventLog> event_log;
    std::unique_ptr<QtPreferences> preferences;
    std::uint64_t logged_entered{}, logged_left{};
    QString detection_model;
    QString detection_error;
    DetectionCores detection_cores{DetectionCores::Dual};
    QString detection_core_name{"dual"};
    QString detection_preprocessing{"auto"};
    bool fixed_detection_rate{false};
    bool speech_limit_detection{false};
    bool detection_media_busy{false};
    QElapsedTimer detection_headroom;
    QElapsedTimer detection_fps_window;
    std::uint64_t detection_window_frames{};
    double detection_recent_fps{};
    std::uint64_t detection_capture_gaps{}, detection_pressure_events{};
    unsigned detection_resume_delay_ms{3000};

    bool manages_detection() const
    {
        return source == "camera"
               && (camera_profile_name == "4k60" || camera_profile_name == "1080p60")
               && !fixed_detection_rate;
    }

    bool shared_4k_preview() const
    {
        return source == "camera" && camera_profile_name == "4k60"
               && qEnvironmentVariableIsSet("K7_DEMAND");
    }

    bool concurrent_detection() const
    {
        return source == "camera" && camera_profile_name == "1080p60";
    }
    unsigned initial_detection_rate() const
    {
        if (shared_4k_preview()) return 15;
        if (detection_media_busy && !concurrent_detection())
        {
            return 0;
        }
        return speech_limit_detection ? 15 : 30;
    }

    std::shared_ptr<PresentationCounters> presentations{std::make_shared<PresentationCounters>()};
    qint64 preview_elapsed_ms{0};

    QJsonObject network_report(const SharedVideoSnapshot& shared) const
    {
        return QJsonObject{
            {"enabled", this->source == "network"},
            {"decoder", QString::fromStdString(shared.decoder)},
            {"video_caps", QString::fromStdString(shared.raw_caps)},
            {"audio_buffers", static_cast<qint64>(shared.audio_frames)},
            {"retries", static_cast<int>(this->network_recovery.retries())},
            {"generation", static_cast<qint64>(this->network_recovery.generation())},
            {"recovering", this->network_recovery.waiting()},
            {"last_failure", this->network_failure},
            {"timeline", timeline_report(shared.timeline)},
            {"timestamp_guard", shared.timestamp_guard_enabled},
            {"timestamp_fault", QString::fromStdString(shared.timestamp_fault)},
            {"timestamp_rejected", static_cast<qint64>(shared.timestamp_rejected)},
            {"audio_delivery",
             QJsonObject{
                 {"scope",
                  "source-wide subscriber attempts; first PTS uses first accepting target clock"},
                 {"target_not_ready", static_cast<qint64>(shared.audio_target_not_ready)},
                 {"invalid_time", static_cast<qint64>(shared.audio_invalid_time)},
                 {"before_target_base", static_cast<qint64>(shared.audio_before_target_base)},
                 {"submitted", static_cast<qint64>(shared.audio_submitted)},
                 {"first_submitted_pts_ms",
                  shared.audio_first_submitted_pts_ns == UINT64_MAX
                      ? QJsonValue(QJsonValue::Null)
                      : QJsonValue(double(shared.audio_first_submitted_pts_ns) / 1e6)}}}};
    }

    QJsonObject detection_report(const DetectionSnapshot& detection) const
    {
        return QJsonObject{
            {"model", this->detection_model},
            {"backend", "RKNN NPU; no CPU fallback"},
            {"cores", this->detection_core_name},
            {"input_size", detection.input_size},
            {"rate_limit", static_cast<int>(this->detection.rate_limit())},
            {"adaptive", manages_detection()},
            {"media_concurrent", concurrent_detection()},
            {"media_rate_limit", shared_4k_preview() ? 15 : concurrent_detection() ? 30 : 0},
            {"recent_fps", detection_recent_fps},
            {"pressure_events", static_cast<qint64>(detection_pressure_events)},
            {"preprocessing", detection.rga ? "RGA NV12 to letterbox RGB" : "GStreamer software"},
            {"isp_selfpath", detection.selfpath},
            {"rga_calls", static_cast<qint64>(detection.rga_calls)},
            {"cpu_range_normalized", detection.range_normalized},
            {"preprocess_ms", detection.preprocess_ms},
            {"mean_preprocess_ms",
             detection.frames ? detection.preprocess_total_ms / detection.frames : 0},
            {"mean_inference_ms",
             detection.frames ? detection.inference_total_ms / detection.frames : 0},
            {"fps",
             detection.elapsed_ms > 0 ? detection.frames * 1000.0 / detection.elapsed_ms : 0},
            {"active", detection.active},
            {"ready", detection.ready},
            {"usable", detection.usable},
            {"result_age_ms", detection.result_age_ms},
            {"freshness_budget_ms", 250},
            {"person_count", static_cast<int>(std::count_if(detection.boxes.begin(), detection.boxes.end(),
                 [](const Detection& box) { return box.category == 0; }))},
            {"motion_ready", detection.motion.ready},
            {"motion_scene_change", detection.motion.scene_change},
            {"motion_changed_fraction", detection.motion.changed_fraction},
            {"motion_regions", static_cast<int>(detection.motion.regions.size())},
            {"motion_input_ns", static_cast<qint64>(detection.motion.input_ns)},
            {"frames", static_cast<qint64>(detection.frames)},
            {"stale_results", static_cast<qint64>(detection.stale_results)},
            {"peak_boxes", static_cast<qint64>(detection.peak_boxes)},
            {"input_clock_ns", static_cast<qint64>(detection.input_ns)},
            {"visual_matches", static_cast<qint64>(detection.visual_matches)},
            {"visual_motion_matches", static_cast<qint64>(detection.visual_motion_matches)},
            {"inference_ms", detection.inference_ms},
            {"frame_age_ms", detection.frame_age_ms},
            {"error",
             this->detection_error.isEmpty() ? QString::fromStdString(detection.error)
                                             : this->detection_error}};
    }

    bool use_direct_display() const
    {
        return automatic_display ? source == "camera" && !render_effects : drm;
    }

    QQuickItem* display_item() const
    {
        return drm && geometry ? geometry : item;
    }

    void replace_sink(bool direct)
    {
        const char* factory =
            direct ? (unified_atomic_display() ? "fakesink" : "kmssink") : "qmlglsink";
        auto* replacement = gst_element_factory_make(factory, "qt-video-sink");
        if (!replacement)
        {
            throw std::runtime_error(std::string("Missing preview sink: ") + factory);
        }
        gst_object_ref_sink(replacement);
        if (sink)
        {
            gst_object_unref(sink);
        }
        sink = replacement;
        drm = direct;
    }

    void update_sink_stats()
    {
        if (preview_resize
            && g_object_class_find_property(G_OBJECT_GET_CLASS(preview_resize), "dma-frames"))
        {
            g_object_get(preview_resize,
                         "dma-frames",
                         &rga_dma_frames,
                         "cpu-map-attempts",
                         &preview_cpu_map_attempts,
                         "rga-total-us",
                         &rga_total_us,
                         nullptr);
        }
        if (rate)
        {
            guint64 value = 0;
            g_object_get(rate, "drop", &value, nullptr);
            rate_dropped = value;
            g_object_get(rate, "duplicate", &value, nullptr);
            rate_duplicated = value;
        }
        GstStructure* stats = nullptr;
        g_object_get(sink, "stats", &stats, nullptr);
        if (stats)
        {
            guint64 value = 0;
            if (gst_structure_get_uint64(stats, "rendered", &value))
            {
                rendered = value;
            }
            if (gst_structure_get_uint64(stats, "dropped", &value))
            {
                dropped = value;
            }
            gst_structure_free(stats);
        }
        if (drm && unified_atomic_display())
        {
            rendered =
                static_cast<qulonglong>(drm_preview.report().value("presented_frames").toDouble());
        }
    }

    void create_pipeline()
    {
        remote.suspend();
        if (drm)
        {
            // kmssink 1.24 caches the detected driver name but closes its fd
            // at NULL. Reusing that object rejects the next external fd and
            // attempts a second DRM owner. A new sink has no stale state.
            replace_sink(true);
        }
        pipeline = gst_pipeline_new("qt-preview");
        if (!pipeline)
        {
            throw std::runtime_error("Cannot allocate preview pipeline");
        }
        auto* input = add_element(pipeline, "appsrc", "camera");
        auto* input_filter = add_element(pipeline, "capsfilter", "input-format");
        auto* queue = drm ? nullptr : add_element(pipeline, "queue", "preview-queue");
        // A <=60 FPS camera needs no temporal resampler on the 60 Hz DRM plane.
        // Videorate retains a previous source buffer even in drop-only mode.
        const bool direct_camera_rate = drm && source == "camera"
                                        && camera_profile(camera_profile_name).fps <= 60;
        auto* rate_element = add_element(pipeline,
                                        direct_camera_rate ? "identity" : "videorate",
                                        "preview-rate");
        rate = direct_camera_rate ? nullptr : rate_element;
        auto* rate_filter = add_element(pipeline, "capsfilter", "preview-framerate");
        auto* upload = drm ? nullptr : add_element(pipeline, "glupload", "video-upload");
        auto* convert = drm ? nullptr : add_element(pipeline, "glcolorconvert", "video-convert");
        const char* resize_factory = "identity";
#if RKROBOT_UI_K7
        if (source == "camera" && !drm)
        {
            if (!register_preview_resize())
            {
                throw std::runtime_error("Cannot register RGA preview resize");
            }
            resize_factory = "rkpreviewresize";
        }
#endif
        auto* resize = add_element(pipeline, resize_factory, "preview-resize");
        preview_resize = resize;
        rga_dma_frames = preview_cpu_map_attempts = 0;
        auto* output_filter = drm ? nullptr : add_element(pipeline, "capsfilter", "texture-format");
        // Some capture drivers advertise a rate that differs from real PTS.
        // Bound GPU work by timestamps without changing the sensor driver.
        preview_rate_limit = source == "camera" ? camera_profile(camera_profile_name).fps : 30;
        if (drm)
        {
            // This product's HDMI output is 60 Hz. Recording/publishing retain
            // the full source rate through their independent shared-source queues.
            preview_rate_limit = std::min(preview_rate_limit, 60U);
        }
        const bool network_preview = source == "network";
        if (rate)
        {
            g_object_set(rate,
                         "drop-only",
                         !network_preview,
                         "max-rate",
                         static_cast<int>(preview_rate_limit),
                         nullptr);
        }
        if (network_preview)
        {
            // The source may report 0/1. Adapt only presentation; shared-source PTS stay untouched.
            g_object_set(rate,
                         "skip-to-first",
                         TRUE,
                         "max-closing-segment-duplication-duration",
                         guint64{0},
                         nullptr);
        }
        const auto rate_text =
            network_preview ? "video/x-raw,framerate=" + std::to_string(preview_rate_limit) + "/1"
                            : "video/x-raw,framerate=(fraction)[1/1,"
                                  + std::to_string(preview_rate_limit) + "/1]";
        auto* rate_caps = gst_caps_from_string(rate_text.c_str());
        g_object_set(rate_filter, "caps", rate_caps, nullptr);
        gst_caps_unref(rate_caps);
        if (queue)
        {
            g_object_set(queue,
                         "max-size-buffers",
                         drm ? 1u : 2u,
                         "max-size-bytes",
                         0u,
                         "max-size-time",
                         guint64{0},
                         "leaky",
                         2,
                         nullptr);
            queue_observer.attach(queue);
        }
        if (!drm)
        {
            auto* texture_caps = gst_caps_from_string("video/x-raw(memory:GLMemory),format=RGBA");
            g_object_set(output_filter, "caps", texture_caps, nullptr);
            gst_caps_unref(texture_caps);
        }
        if (!gst_bin_add(GST_BIN(pipeline), sink))
        {
            throw std::runtime_error("Cannot attach Qt sink");
        }
        if (drm)
        {
            drm_preview.configure(sink, window, display_item());
            if (!gst_element_link_many(
                    input, input_filter, rate_element, rate_filter, resize, sink, nullptr))
            {
                throw std::runtime_error("Cannot link DMA camera to DRM plane");
            }
        }
        else
        {
            g_object_set(sink,
                         "widget",
                         item,
                         "sync",
                         // Camera frames are sensor-paced; Qt presents the newest
                         // texture. Network/test playback retains clock pacing.
                         source != "camera",
                         "qos",
                         // The latest-frame queue already bounds work. Do not let
                         // late UI presentation discard upstream GL conversion.
                         FALSE,
                         "max-lateness",
                         gint64{40000000},
                         nullptr);
            if (!gst_element_link_many(input,
                                       input_filter,
                                       queue,
                                       rate_element,
                                       rate_filter,
                                       resize,
                                       upload,
                                       convert,
                                       output_filter,
                                       sink,
                                       nullptr))
            {
                throw std::runtime_error("Cannot link NV12 -> GLMemory -> Qt preview");
            }
        }
        auto* pad = gst_element_get_static_pad(input_filter, "src");
        auto* counter = new std::shared_ptr<FrameCounters>(frames);
        gst_pad_add_probe(pad,
                          GST_PAD_PROBE_TYPE_BUFFER,
                          count_frame,
                          counter,
                          [](gpointer value)
                          {
                              delete static_cast<std::shared_ptr<FrameCounters>*>(value);
                          });
        gst_object_unref(pad);
        // Preview consumes the freshest frame. Recording keeps its own ordered queue.
        shared_video->attach(pipeline, drm ? SharedDeliveryPolicy::SinglePendingVideo
                                           : SharedDeliveryPolicy::LatestFrame);
        bus = gst_element_get_bus(pipeline);
        if (drm)
        {
            remote.set_video_sink(sink);
        }
    }
};

QtVideoSession::QtVideoSession(QString source, QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    impl_->event_policy.fast_person_confirmation = qEnvironmentVariableIntValue("RKROBOT_FAST_PERSON") == 1;
    const int keep_event_files = qEnvironmentVariableIntValue("RKROBOT_EVENT_KEEP_FILES");
    if (keep_event_files >= 2 && keep_event_files <= 1000)
        impl_->event_policy.keep_files = unsigned(keep_event_files);
    impl_->roi.set_enabled(false);
    impl_->source = std::move(source);
    impl_->recording = std::make_unique<QtRecordingController>(impl_->source == "camera", this);
    impl_->snapshot = std::make_unique<QtSnapshotController>(this);
    impl_->roi_capture = std::make_unique<QtRoiCapture>(
        *impl_->snapshot,
        [this]
        {
            return impl_->shared_video;
        },
        this);
    impl_->event_log = std::make_unique<QtEventLog>(this);
    impl_->preferences = std::make_unique<QtPreferences>(this);
    QObject::connect(impl_->roi_capture.get(),
                     &QtRoiCapture::eventRecorded,
                     impl_->event_log.get(),
                     &QtEventLog::append);
    impl_->input = std::make_unique<QtInputController>(*this, this);
    impl_->publisher = std::make_unique<QtPublishController>(this);
    impl_->audio = std::make_unique<QtAudioPlayback>(this);
    impl_->tasks = std::make_unique<QtTaskService>(*this);
    impl_->interaction = std::make_unique<QtInteractionController>(*this, this);
    // Load before QQmlApplicationEngine so GstGLVideoItem is registered.
    // Registration is still needed by the existing QML component, even when
    // its hidden texture item is replaced by the hardware overlay.
    auto* qml_registration = gst_element_factory_make("qmlglsink", nullptr);
    if (qml_registration)
    {
        gst_object_unref(qml_registration);
    }
    impl_->replace_sink(impl_->use_direct_display());
    timer_.setInterval(100);
    connect(&timer_, &QTimer::timeout, this, &QtVideoSession::poll);
    // Network viewers consume the same confirmed person tracks as the local display.
    // Publish a latest-only snapshot in the private runtime tmpfs, never video pixels.
    if (!managedPanel() && qEnvironmentVariableIsSet("K7_DEMAND"))
    {
        auto* boxes = new QTimer(this);
        connect(boxes, &QTimer::timeout, this, [this] {
            const auto stats = impl_->detection.snapshot();
            const auto displayed = impl_->drm ? impl_->drm_preview.presented_input_ns() : 0;
            QJsonArray people;
            if (stats.usable)
                for (const auto& box : impl_->detection.display_boxes(displayed))
                    if (box.category == 0)
                        people.append(QJsonArray{box.x, box.y, box.width, box.height});
            const QJsonObject packet{
                {"active", stats.active}, {"ready", stats.usable}, {"people", people},
                {"frame", static_cast<qint64>(stats.frames)},
                {"rate", static_cast<int>(impl_->detection.rate_limit())},
                {"age", stats.frame_age_ms + stats.result_age_ms},
                {"pressure", static_cast<qint64>(impl_->detection_pressure_events)},
                {"hits", static_cast<int>(std::count_if(stats.boxes.begin(), stats.boxes.end(),
                    [](const Detection& box) { return box.category == 0; }))}};
            QSaveFile file("/run/rk3576-monitor/people.json");
            if (file.open(QIODevice::WriteOnly))
            {
                file.write(QJsonDocument(packet).toJson(QJsonDocument::Compact));
                file.commit();
            }
        });
        boxes->start(66);
    }

    detection_overlay_timer_.setTimerType(Qt::PreciseTimer);
    detection_overlay_timer_.setInterval(16);
    connect(&detection_overlay_timer_, &QTimer::timeout,
            this, &QtVideoSession::detectionOverlayChanged);
    timer_.start();
}

QtVideoSession::~QtVideoSession()
{
    shutdown();
    if (impl_->sink)
    {
        gst_object_unref(impl_->sink);
    }
}

bool QtVideoSession::check_dependencies(QString& error) const
{
    if (impl_->drm && (impl_->source != "camera" || !RKROBOT_UI_K7))
    {
        error = "DRM direct display currently requires the K7 camera source";
        return false;
    }

    try
    {
        gst_init(nullptr, nullptr);
        ensure_mpp_color_backend();
    }
    catch (const std::exception& failure)
    {
        error = QString::fromUtf8(failure.what());
        return false;
    }
    std::vector<const char*> required{"appsrc",
                                      "fakesink",
                                      "capsfilter",
                                      "queue",
                                      "videorate",
                                      "glupload",
                                      "glcolorconvert",
                                      "glcolorscale"};
    if (impl_->source == "network")
    {
        if (!impl_->network)
        {
            error = "Network source is not configured";
            return false;
        }
        validate_stream_options(*impl_->network);
        required.insert(required.end(),
                        {"srtsrc",
                         "tsdemux",
                         "h265parse",
                         "aacparse",
                         "faad",
                         RKROBOT_UI_K7 ? "mppvideodec" : "avdec_h265"});
    }
    else
    {
        required.push_back(impl_->source == "camera" ? "v4l2src" : "videotestsrc");
    }
    if (!impl_->sink)
    {
        error = "Missing qmlglsink; set the project Qt plugin runtime path";
        return false;
    }
    for (const auto* name : required)
    {
        auto* factory = gst_element_factory_find(name);
        if (!factory)
        {
            error = QString("Missing GStreamer factory: %1").arg(name);
            return false;
        }
        gst_object_unref(factory);
    }
    return true;
}

void QtVideoSession::attach(QQuickWindow* window, QQuickItem* item)
{
    impl_->window = window;
    impl_->item = item;
    impl_->geometry = window->findChild<QQuickItem*>("drmGeometry");
    impl_->recording->playback_controller()->attach(
        window, window->findChild<QQuickItem*>("recordingPlaybackSurface"));
    if (impl_->drm || impl_->automatic_display)
    {
        impl_->remote.attach(window);
    }
    const auto counters = impl_->presentations;
    connect(
        window,
        &QQuickWindow::frameSwapped,
        this,
        [counters]
        {
            // frameSwapped is emitted by the render thread. Never touch QML here.
            if (!counters->active.load())
            {
                return;
            }
            const auto now = g_get_monotonic_time();
            const auto previous = counters->last_us.exchange(now);
            ++counters->swaps;
            if (previous)
            {
                const auto gap = now - previous;
                auto peak = counters->longest_gap_us.load();
                while (gap > peak && !counters->longest_gap_us.compare_exchange_weak(peak, gap))
                {
                }
            }
        },
        Qt::DirectConnection);
}

void QtVideoSession::ensure_source()
{
    if (!impl_->shared_video)
    {
        if (impl_->source == "network")
        {
            if (!impl_->network)
            {
                throw std::logic_error("Network source is not configured");
            }
            impl_->shared_video =
                std::make_shared<SharedVideoSource>(*impl_->network, impl_->network_timing);
        }
        else
        {
            impl_->shared_video = std::make_shared<SharedVideoSource>(impl_->source == "camera",
                                                                      impl_->camera_profile_name);
        }
        ++impl_->source_instances;
        impl_->camera_format_restored = impl_->source != "camera";
    }
}

void QtVideoSession::release_source_if_idle()
{
    if (impl_->shared_video && !impl_->pipeline && !impl_->recording->active()
        && !impl_->snapshot->active() && !impl_->publisher->active())
    {
        impl_->last_shared = impl_->shared_video->snapshot();
        impl_->camera_format_restored = impl_->shared_video->close();
        impl_->shared_video.reset();
        if (!impl_->camera_format_restored)
        {
            ++impl_->errors;
            impl_->last_error = "shared camera format restoration failed";
        }
    }
}

void QtVideoSession::configure_recording(QString directory,
                                         bool microphone,
                                         std::uint64_t budget_bytes)
{
    stop_event_recording();
    impl_->event_last = {};
    impl_->event_directory = managedPanel()?QStringLiteral("/data/device/events"):QDir(directory).absoluteFilePath("events");
    impl_->recording->configure(std::move(directory), microphone, budget_bytes);
}

void QtVideoSession::configure_camera_profile(QString profile)
{
    if (impl_->pipeline || impl_->shared_video)
    {
        throw std::logic_error("Camera profile requires an idle source");
    }
    if (cameraBootMode() == "hdr2")
        profile = QStringLiteral("4k30");
    camera_profile(profile.toStdString());
    impl_->camera_profile_name = profile.toStdString();
}

QString QtVideoSession::camera_profile_name() const
{
    return QString::fromStdString(impl_->camera_profile_name);
}

QString QtVideoSession::capture_resolution() const
{
    const auto state = impl_->shared_video ? impl_->shared_video->snapshot() : impl_->last_shared;
    if (state.width <= 0 || state.height <= 0)
    {
        return QStringLiteral("等待采集帧");
    }
    return QStringLiteral("%1 × %2%3")
        .arg(state.width)
        .arg(state.height)
        .arg(impl_->shared_video ? QString{} : QStringLiteral("（上次输出）"));
}

QString QtVideoSession::wiredAddress() const
{
    ifaddrs* interfaces = nullptr;
    if (getifaddrs(&interfaces) != 0)
        return {};

    const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> addresses(interfaces, freeifaddrs);
    for (auto* entry = interfaces; entry; entry = entry->ifa_next)
    {
        if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET
            || !(entry->ifa_flags & IFF_UP) || (entry->ifa_flags & IFF_LOOPBACK))
            continue;
        const QString path = QStringLiteral("/sys/class/net/") + QString::fromLatin1(entry->ifa_name);
        if (!QFileInfo::exists(path + "/device") || QFileInfo::exists(path + "/wireless"))
            continue;
        const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
        const auto value = ntohl(ipv4->sin_addr.s_addr);
        if (value == INADDR_ANY || (value & 0xffff0000u) == 0xa9fe0000u)
            continue;
        char buffer[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &ipv4->sin_addr, buffer, sizeof(buffer)))
            return QString::fromLatin1(buffer);
    }
    return {};
}

QString QtVideoSession::cameraBootMode() const
{
    const QString node = QStringLiteral("/sys/bus/i2c/devices/8-001a/of_node/");
    QFile clock(node + "assigned-clock-rates");
    if (!clock.open(QIODevice::ReadOnly))
        return {};
    const QByteArray rate = clock.readAll().toHex();
    QFile mode(node + "rockchip,camera-hdr-mode");
    const QByteArray hdr = mode.open(QIODevice::ReadOnly) ? mode.readAll().toHex() : QByteArray{};
    if (rate == QByteArray::number(37125000, 16).rightJustified(8, '0') && hdr == "00000005")
        return QStringLiteral("hdr2");
    if (rate == "016e3600" && (hdr.isEmpty() || hdr == "00000000"))
        return QStringLiteral("linear");
    return {};
}

QString QtVideoSession::bootSwitchNotice() const
{
    return impl_->boot_switch_notice;
}

void QtVideoSession::switchCameraBootMode()
{
    const QString current = cameraBootMode();
    if (current.isEmpty() || impl_->switching_boot || !camera_profile_editable()
        || impl_->publisher->active() || impl_->recording->active() || impl_->snapshot->active()
        || recording_export_active() || recording_playback_active() || event_recording_enabled())
        return;
    const QString target = current == "linear" ? "hdr2" : "linear";
    auto* process = new QProcess(this);
    impl_->switching_boot = true;
    impl_->boot_switch_notice = QStringLiteral("正在校验启动镜像，请保持供电");
    emit changed();
    auto failed = [this]() {
        impl_->switching_boot = false;
        impl_->boot_switch_notice = QStringLiteral("切换失败，请查看 k7-camera-mode 服务日志");
        emit changed();
    };
    connect(process, &QProcess::errorOccurred, this, [process, failed](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) { failed(); process->deleteLater(); }
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [process, failed](int code, QProcess::ExitStatus status) {
        if (code != 0 || status != QProcess::NormalExit) failed();
        process->deleteLater();
    });
    process->start(QStringLiteral("/usr/bin/systemctl"),
                   {QStringLiteral("start"), "k7-camera-mode@" + target + ".service"});
}

bool QtVideoSession::camera_profile_editable() const
{
    return impl_->source == "camera" && !qEnvironmentVariableIsSet("RKROBOT_DMA_SOCKET")
           && !impl_->pipeline && !impl_->shared_video;
}

bool QtVideoSession::selectCameraProfile(QString profile)
{
    if (!camera_profile_editable())
    {
        return false;
    }
    try
    {
        configure_camera_profile(std::move(profile));
    }
    catch (const std::invalid_argument&)
    {
        return false;
    }
    emit changed();
    return true;
}

QObject* QtVideoSession::recording() const
{
    return impl_->recording.get();
}

QVariantMap QtVideoSession::event_recording() const
{
    auto state = impl_->events ? impl_->events->snapshot() : impl_->event_last;
    state["enabled"] = impl_->event_enabled;
    state["mode_ready"] = impl_->event_mode_ready;
    state["pre_seconds"] = int(impl_->event_policy.pre_seconds);
    state["post_seconds"] = int(impl_->event_policy.post_seconds);
    state["record_person"] = impl_->event_policy.record_person;
    state["record_motion"] = impl_->event_policy.record_motion;
    state["notice"] = state.value("storage_waiting").toBool()
        ? QStringLiteral("录像容量不足，空间释放后将尝试保存新事件")
        : impl_->event_notice;
    if(managedPanel()){
        state["mode_ready"]=true;
        auto request=monitorJson(armPath);
        auto remote=monitorJson(QStringLiteral("/run/rk3576-monitor/events.json"));
        state["enabled"]=!request.isEmpty();
        if(!request.isEmpty()){
            for(auto i=remote.begin();i!=remote.end();++i)
                if(i.key()!="enabled")state[i.key()]=i.value();
            state["pre_seconds"]=request["pre"];
            state["post_seconds"]=request["post"];
            state["record_person"]=request["person"];
            state["record_motion"]=request["motion"];
            auto stamp=remote["stamp"].toString().toLongLong();
            state["notice"]=g_get_monotonic_time()-stamp<2000000 && remote["enabled"].toBool()
                ?QStringLiteral("独立事件服务运行中"):QStringLiteral("等待事件服务就绪");
            if (g_get_monotonic_time()-stamp<2000000 && remote["pending_jobs"].toInt()>0)
                state["notice"]=QStringLiteral("正在延录或保存，请稍后关闭");
        }
    }
    if (!state.contains("phase"))
    {
        state["phase"] = "Disabled";
    }
    if (!state.contains("recent"))
    {
        state["recent"] = QJsonArray{};
    }
    return state.toVariantMap();
}

void QtVideoSession::configure_event_backend(EventRecordingPolicy policy,
                                             std::function<void(const char*)> hook)
{
    if (impl_->event_enabled)
    {
        throw std::logic_error("Event recorder is active");
    }
    stop_event_recording();
    impl_->event_policy = policy;
    impl_->event_store_hook = std::move(hook);
}

bool QtVideoSession::event_recording_enabled() const
{
    return managedPanel()?QFile::exists(armPath):impl_->event_enabled;
}

void QtVideoSession::stop_event_recording()
{
    impl_->event_subscription.reset();
    impl_->event_encoder.reset();
    impl_->event_enabled = false;
    if (impl_->events)
    {
        impl_->events->close();
        impl_->event_last = impl_->events->snapshot();
        impl_->events.reset();
        impl_->event_notice = impl_->event_last.value("interrupted").toInt() > 0
                                  ? QStringLiteral("未完成的事件已中断，不计入有效录像")
                                  : QStringLiteral("事件录像已关闭");
    }
}

void QtVideoSession::toggleEventRecording()
{
    if(managedPanel()){
        stop_event_recording();
        if(QFile::exists(armPath)){
            if (monitorJson(QStringLiteral("/run/rk3576-monitor/events.json"))["pending_jobs"].toInt() > 0)
            {
                emit changed();
                return;
            }
            impl_->event_notice=QFile::remove(armPath)?QStringLiteral("正在结束事件录像"):QStringLiteral("无法关闭事件录像");
        }else{
            const auto& p=impl_->event_policy;
            QJsonObject obj{{"pre",int(p.pre_seconds)},{"post",int(p.post_seconds)},
                                  {"person",p.record_person},{"motion",p.record_motion}};
            const auto area=impl_->roi.snapshot();
            if(area.enabled)obj["region"]=QJsonArray{area.region.x,area.region.y,area.region.width,area.region.height};
            QSaveFile file(armPath);
            auto bytes=QJsonDocument(obj).toJson(QJsonDocument::Compact);
            if(!file.open(QIODevice::WriteOnly)||file.write(bytes)!=bytes.size()||!file.commit())
                impl_->event_notice=QStringLiteral("无法启用事件录像");
        }
        emit changed();
        return;
    }
    const auto reject = [&](const QString& notice)
    {
        impl_->event_notice = notice;
        emit changed();
    };
    if (impl_->event_enabled)
    {
        if (impl_->events->snapshot().value("pending_jobs").toInt() > 0)
        {
            reject(QStringLiteral("事件正在延录或保存，请等待完成后关闭"));
            return;
        }
        stop_event_recording();
        impl_->event_notice = QStringLiteral("事件录像已关闭");
        update_detection_budget();
        emit changed();
        return;
    }
    if (impl_->phase != "Playing" || impl_->source != "camera"
        || impl_->camera_profile_name != "1080p60" || recording_playback_active())
    {
        reject(QStringLiteral("请先使用1080p60并发模式启动相机并结束回放"));
        return;
    }
    QFile route("/proc/rkisp-vir2");
    impl_->event_mode_ready =
        route.open(QIODevice::ReadOnly) && route.readAll().contains("Isp online frame:");
    if (!impl_->event_mode_ready)
    {
        reject(QStringLiteral("当前不是已验证的在线并发模式，请先切换运行模式"));
        return;
    }
    if (!impl_->tasks->report().value("resources").toObject().value("admit_new").toBool())
    {
        reject(QStringLiteral("当前资源不足，暂不能开启事件录像"));
        return;
    }
    try
    {
        stop_event_recording();
        auto encoder = impl_->recording->shared_video_encoder();
        if (!encoder)
        {
            encoder = impl_->publisher->shared_video_encoder();
        }
        update_detection_budget(true);
        if (!encoder)
        {
            encoder = std::make_shared<SharedVideoEncoder>(
                impl_->shared_video, impl_->shared_video->recording_bitrate(), 60, SharedVideoEncoder::configured_codec());
        }
        auto policy = impl_->event_policy;
        policy.hevc = encoder->hevc();
        impl_->events = std::make_shared<EventRecorder>(
            impl_->event_directory.toStdString(), policy, impl_->event_store_hook);
        impl_->event_encoder = encoder;
        const std::weak_ptr<EventRecorder> target = impl_->events;
        impl_->event_subscription = encoder->observe(
            [target](GstBuffer* buffer, std::uint64_t origin)
            {
                if (auto recorder = target.lock())
                {
                    recorder->push(buffer, origin);
                }
            });
        impl_->event_enabled = true;
        impl_->event_notice = QStringLiteral("事件预录已开启 · 人形/运动 · 静音");
        if (!detecting())
        {
            toggleDetection();
        }
        update_detection_budget();
    }
    catch (const std::exception& error)
    {
        stop_event_recording();
        impl_->event_notice = QStringLiteral("开启失败：") + QString::fromUtf8(error.what());
        update_detection_budget();
    }
    emit changed();
}

void QtVideoSession::refreshEventRecordings()
{
    if(managedPanel() && (QFile::exists(armPath) ||
       monitorJson(QStringLiteral("/run/rk3576-monitor/events.json"))["enabled"].toBool())){
        emit changed();return;
    }
    QFile route("/proc/rkisp-vir2");
    impl_->event_mode_ready = impl_->phase == "Playing" && impl_->camera_profile_name == "1080p60"
                              && route.open(QIODevice::ReadOnly)
                              && route.readAll().contains("Isp online frame:");
    try
    {
        if (impl_->events && !impl_->event_enabled
            && impl_->events->snapshot().value("phase") == "Error")
        {
            stop_event_recording();
        }
        if (!impl_->events)
        {
            impl_->events = std::make_shared<EventRecorder>(
                impl_->event_directory.toStdString(), impl_->event_policy, impl_->event_store_hook);
        }
        impl_->events->refresh();
    }
    catch (const std::exception& error)
    {
        impl_->event_notice = QStringLiteral("事件目录不可用：") + QString::fromUtf8(error.what());
    }
    emit changed();
}

void QtVideoSession::searchEventRecordings(QString kind, unsigned hours)
{
    if (hours > 720)
    {
        return;
    }
    refreshEventRecordings();
    if (!impl_->events)
    {
        return;
    }
    const auto from = hours ? QDateTime::currentMSecsSinceEpoch() - qint64(hours) * 3600000 : 0;
    try
    {
        impl_->events->search(kind.toStdString(), from);
    }
    catch (const std::exception&)
    {
        impl_->event_notice = QStringLiteral("事件检索条件不合法");
    }
    emit changed();
}

void QtVideoSession::nextEventRecordings()
{
    if (impl_->events)
    {
        impl_->events->next_page();
    }
    emit changed();
}

bool QtVideoSession::setEventRecordingPolicy(unsigned pre, unsigned post, bool person, bool motion)
{
    if (event_recording_enabled() || pre < 1 || pre > 10 || post < 1 || post > 30)
    {
        return false;
    }
    impl_->event_policy.pre_seconds = pre;
    impl_->event_policy.post_seconds = post;
    impl_->event_policy.record_person = person;
    impl_->event_policy.record_motion = motion;
    emit changed();
    return true;
}

void QtVideoSession::requestEventMode()
{
    if (!RKROBOT_UI_K7 || impl_->source != "camera" || impl_->event_enabled
        || impl_->recording->active() || impl_->publisher->active() || recording_playback_active())
    {
        impl_->event_notice = QStringLiteral("请先结束录制、推流、回放任务，再切换事件档位");
    }
    else if (QProcess::startDetached("/bin/systemctl",
                                     {"--no-block", "start", "rk3576-camera-concurrent.service"}))
    {
        impl_->event_notice = QStringLiteral("正在切换1080p60，界面重新出现后可开启事件录像");
    }
    else
    {
        impl_->event_notice = QStringLiteral("未能提交模式切换，请检查运行服务");
    }
    emit changed();
}

void QtVideoSession::markEvent()
{
    if(managedPanel()){
        if(QFile::exists(armPath)){
            QFile request(QStringLiteral("/run/rk3576-monitor/manual"));
            request.open(QIODevice::WriteOnly);
        }
        return;
    }
    if (!impl_->event_enabled || !impl_->events)
    {
        return;
    }
    const auto time = gst_util_get_timestamp();
    impl_->events->trigger("manual-" + std::to_string(time), "manual", time);
    emit changed();
}

void QtVideoSession::playEventRecording(QString artifact)
{
    if (event_recording_enabled() || impl_->recording->active() || impl_->publisher->active()
        || impl_->audio->active() || recording_export_active() || impl_->input->busy())
    {
        impl_->recording->playback_controller()->reject(
            QStringLiteral("请先关闭事件录像并结束其他录制任务"));
        return;
    }
    stop_preview(true);
    refreshEventRecordings();
    if (impl_->events)
    {
        impl_->recording->playback_controller()->begin(
            artifact, impl_->events->open(artifact.toStdString()), false);
    }
}

void QtVideoSession::startRecording()
{
    impl_->tasks->submit(TaskKind::Recording);
}

void QtVideoSession::begin_recording_task()
{
    if (recording_export_active())
    {
        impl_->recording->reject(QStringLiteral("请先等待导出完成或取消导出"));
        return;
    }
    if (recording_playback_active())
    {
        impl_->recording->reject(QStringLiteral("请先结束录像回放"));
        return;
    }
    if (impl_->phase == "Recovering")
    {
        impl_->recording->reject(QStringLiteral("网络输入正在恢复，请在新画面出现后重新录像"));
        return;
    }
    if (impl_->publisher->active() && !concurrent_encoding_allowed())
    {
        impl_->recording->reject(QStringLiteral(
            "并发录像与推流支持720p/30、1080p/30、1080p/60和4K/60，请先停止推流再切换画质"));
        return;
    }
    try
    {
        if (!impl_->pipeline)
        {
            start();
            if (!impl_->pipeline)
            {
                return;
            }
        }
        ensure_source();
        auto audio = impl_->publisher->shared_audio(impl_->recording->microphone());
        update_detection_budget(true);
        auto encoder = impl_->event_encoder ? impl_->event_encoder : impl_->publisher->shared_video_encoder();
        if (!encoder && uses_shared_video_encoder())
        {
            encoder = std::make_shared<SharedVideoEncoder>(
                impl_->shared_video, impl_->shared_video->recording_bitrate(), 30, SharedVideoEncoder::configured_codec());
        }
        impl_->recording->start(impl_->shared_video, std::move(audio), std::move(encoder));
        update_detection_budget();
    }
    catch (const std::exception& error)
    {
        fail(QString::fromUtf8(error.what()));
    }
}

bool QtVideoSession::recording_playback_active() const
{
    return impl_->recording->playback_controller()->active();
}

void QtVideoSession::playRecording(QString artifact)
{
    if (impl_->event_enabled || recording_export_active() || impl_->recording->active() || impl_->publisher->active()
        || impl_->audio->active() || impl_->input->busy())
    {
        impl_->recording->playback_controller()->reject(
            QStringLiteral("请先结束录像、推流和网络声音，再回放录像"));
        return;
    }
    impl_->recording->play(std::move(artifact));
}

bool QtVideoSession::recording_export_active() const
{
    return impl_->recording->export_controller()->active();
}

void QtVideoSession::exportRecording(QString artifact, QString directory)
{
    if (recording_export_active())
    {
        return;
    }
    if (recording_playback_active() || impl_->recording->active() || impl_->publisher->active()
        || impl_->audio->active() || impl_->input->busy())
    {
        impl_->recording->export_controller()->reject(
            QStringLiteral("请先结束录制、推流、回放，再导出录像"), artifact);
        return;
    }
    impl_->recording->export_recording(std::move(artifact), std::move(directory));
}

void QtVideoSession::shutdown()
{
    impl_->tasks->request_shutdown();
    impl_->remote.shutdown();
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.unavailable();
    impl_->publisher->shutdown();
    impl_->snapshot->shutdown();
    impl_->roi_capture->settle();
    impl_->recording->shutdown();
    impl_->tasks->settle();
    stop();
    impl_->event_log->close();
    impl_->preferences->close();
}

void QtVideoSession::set_phase(QString phase, QString detail)
{
    impl_->phase = std::move(phase);
    impl_->detail = std::move(detail);
    emit changed();
}

void QtVideoSession::start()
{
    start_preview(false);
}

void QtVideoSession::start_preview(bool retry)
{
    if (impl_->pipeline || !impl_->window || !impl_->item)
    {
        return;
    }
    if (impl_->source == "network" && !retry)
    {
        impl_->network_recovery.begin();
    }
    try
    {
        impl_->frames = std::make_shared<FrameCounters>();
        impl_->last_frames = impl_->rate_frames = impl_->rendered = impl_->dropped = 0;
        impl_->rate_dropped = impl_->rate_duplicated = 0;
        impl_->fps = 0;
        impl_->video_caps.clear();
        ensure_source();
        impl_->create_pipeline();
        emit displayRectChanged();
        impl_->gate = std::make_shared<StartGate>(impl_->pipeline, impl_->sink);
        impl_->presentations->swaps = 0;
        impl_->presentations->last_us = 0;
        impl_->presentations->longest_gap_us = 0;
        impl_->preview_elapsed_ms = 0;
        impl_->presentations->active = true;
        impl_->started.start();
        impl_->progress.start();
        impl_->rate_timer.start();
        set_phase("Starting", "正在启动视频预览");
        timer_.start();
        if (impl_->drm)
        {
            // KMS needs no GstGL context. Keep blocking state changes off the
            // Qt render thread; the initial Qt modeset has already completed.
            if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING)
                == GST_STATE_CHANGE_FAILURE)
            {
                throw std::runtime_error("DRM preview failed to start");
            }
        }
        else
        {
            impl_->window->scheduleRenderJob(new StartPreview(impl_->gate),
                                             QQuickWindow::BeforeSynchronizingStage);
        }
        impl_->window->update();
    }
    catch (const std::exception& error)
    {
        fail(QString::fromUtf8(error.what()));
    }
}

void QtVideoSession::stop()
{
    stop_preview(true);
}

void QtVideoSession::stop_preview(bool user_stop)
{
    stop_event_recording();
    impl_->remote.suspend();
    if (user_stop)
    {
        impl_->network_recovery.cancel();
    }
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.unavailable();
    impl_->audio->stop();
    if (impl_->presentations->active.exchange(false))
    {
        impl_->preview_elapsed_ms = impl_->started.elapsed();
    }
    detection_overlay_timer_.stop();
    impl_->detection.stop();
    emit detectionOverlayChanged();
    if (impl_->gate)
    {
        std::lock_guard<std::mutex> lock(impl_->gate->mutex);
        impl_->gate->cancelled = true;
        impl_->vendor = impl_->gate->vendor;
        impl_->renderer = impl_->gate->renderer;
        impl_->version = impl_->gate->version;
    }
    if (impl_->pipeline)
    {
        // Do not hold the initialization gate while stopping streaming threads.
        impl_->update_sink_stats();
        gst_element_set_state(impl_->pipeline, GST_STATE_NULL);
        impl_->queue_observer.detach();
        if (impl_->drm)
        {
            impl_->drm_preview.disable();
            emit displayRectChanged();
        }
        else
        {
            g_object_set(impl_->sink, "widget", nullptr, nullptr);
        }
        if (GST_OBJECT_PARENT(impl_->sink) == GST_OBJECT(impl_->pipeline))
        {
            gst_bin_remove(GST_BIN(impl_->pipeline), impl_->sink);
        }
        if (impl_->bus)
        {
            gst_object_unref(impl_->bus);
            impl_->bus = nullptr;
        }
        gst_object_unref(impl_->pipeline);
        impl_->pipeline = nullptr;
        impl_->preview_resize = nullptr;
        impl_->rate = nullptr;
        impl_->gate.reset();
    }
    if (impl_->drm)
    {
        impl_->remote.set_video_sink(nullptr);
    }
    release_source_if_idle();
    if (impl_->phase != "Idle")
    {
        set_phase("Idle", "预览已停止");
    }
}

void QtVideoSession::fail(QString detail)
{
    qWarning("Video session failed: %s", qPrintable(detail));
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.unavailable();
    ++impl_->errors;
    impl_->last_error = detail;
    stop();
    set_phase("Error", std::move(detail));
    emit failed();
}

void QtVideoSession::recover_network(QString detail)
{
    impl_->network_failure = detail;
    const bool retry = impl_->network_recovery.schedule(NetworkRecovery::Clock::now());
    if (impl_->shared_video)
    {
        impl_->shared_video->quiesce_network();
    }
    impl_->audio->stop();
    impl_->publisher->shutdown();
    impl_->snapshot->shutdown();
    impl_->roi_capture->settle();
    impl_->recording->shutdown();
    stop_preview(false);
    if (impl_->shared_video)
    {
        fail("Network consumers did not release the failed source");
        return;
    }
    if (!retry)
    {
        fail("Network input recovery budget exhausted");
        return;
    }
    set_phase("Recovering", "网络输入中断，等待重连；声音和录像不会自动恢复");
    timer_.start();
}

void QtVideoSession::poll()
{
    if (!update_display_geometry())
    {
        return;
    }
    impl_->preferences->poll();
    impl_->event_log->poll();
    const auto event_now = qint64(gst_util_get_timestamp() / GST_MSECOND);
    if(managedPanel() && !impl_->events && event_now >= impl_->event_poll_ms+500){
        impl_->event_poll_ms=event_now;
        emit changed();
    }
    if (impl_->events && event_now >= impl_->event_poll_ms + 500)
    {
        impl_->event_poll_ms = event_now;
        const auto state = impl_->events->snapshot();
        if (impl_->event_enabled && state.value("phase") == "Error")
        {
            impl_->event_notice = QStringLiteral("事件录像停止：") + state.value("error").toString();
            impl_->event_subscription.reset();
            impl_->event_encoder.reset();
            impl_->event_enabled = false;
            update_detection_budget();
        }
        emit changed();
    }
    if (impl_->source == "network"
        && impl_->network_recovery.expired(NetworkRecovery::Clock::now()))
    {
        recover_network("Network input recovery deadline exceeded");
        return;
    }
    if (impl_->network_recovery.waiting())
    {
        if (impl_->network_recovery.take_retry(NetworkRecovery::Clock::now()))
        {
            start_preview(true);
        }
        else
        {
            emit changed();
        }
        return;
    }
    poll_controllers();
    update_detection();
    try
    {
        if (impl_->shared_video)
        {
            impl_->shared_video->check();
        }
    }
    catch (const std::exception& error)
    {
        if (impl_->shared_video && impl_->shared_video->retryable_network_failure())
        {
            recover_network(QString::fromUtf8(error.what()));
            return;
        }
        impl_->publisher->shutdown();
        impl_->snapshot->shutdown();
        impl_->roi_capture->settle();
        impl_->recording->shutdown();
        fail(QString::fromUtf8(error.what()));
        return;
    }
    release_source_if_idle();
    if (!impl_->pipeline)
    {
        return;
    }
    if (!poll_preview_bus())
    {
        return;
    }
    update_preview_progress();
}

bool QtVideoSession::update_display_geometry()
{
    if (impl_->drm && impl_->pipeline)
    {
        try
        {
            const auto previous = impl_->drm_preview.display_rect();
            impl_->drm_preview.update_rectangle(impl_->sink, impl_->display_item());
            if (previous != impl_->drm_preview.display_rect())
            {
                emit displayRectChanged();
            }
        }
        catch (const std::exception& error)
        {
            fail(QString::fromUtf8(error.what()));
            return false;
        }
    }
    return true;
}

void QtVideoSession::poll_controllers()
{
    impl_->audio->poll();
    impl_->publisher->poll();
    impl_->snapshot->poll();
    impl_->recording->poll();
}

void QtVideoSession::update_detection_budget(bool starting_encoder)
{
    auto& s = *impl_;
    if (!s.manages_detection() || !s.shared_video || !s.detection.snapshot().active)
    {
        return;
    }

    const auto gaps = s.shared_video->snapshot().capture_sequence_gaps;
    const bool pressure = gaps > s.detection_capture_gaps;
    s.detection_capture_gaps = gaps;
    const bool busy = starting_encoder || s.event_enabled || s.recording->active() || s.publisher->active();
    const auto rate = s.detection.rate_limit();
    unsigned next = rate;
    if (s.shared_4k_preview())
    {
        // The external publisher does not change the Qt publisher state.
        // Do not cycle between 60 fps and a closed valve after a CIF gap.
        s.detection_media_busy = busy;
        if (pressure)
        {
            ++s.detection_pressure_events;
            next = rate > 15 ? 15 : 10;
            s.detection_headroom.start();
        }
        else if (s.detection_headroom.elapsed() >= 30000 && rate < 30)
        {
            next = rate < 15 ? 15 : 30;
            s.detection_headroom.restart();
        }
        if (busy) next = std::min(next, 15U);
    }
    else if (pressure || busy != s.detection_media_busy)
    {
        s.detection_media_busy = busy;
        if (pressure)
        {
            ++s.detection_pressure_events;
        }
        s.detection_resume_delay_ms = pressure ? 30000 : 3000;
        s.detection_headroom.start();
        if (s.concurrent_detection())
        {
            // Keep perception alive; reduce optional work without stopping the model.
            next = pressure ? (rate > 30 ? 30 : 15) : std::min(rate ? rate : 30U, 30U);
        }
        else
        {
            next = busy || !pressure || rate <= 15 ? 0 : (rate > 30 ? 30 : 15);
        }
    }
    else if ((!busy || s.concurrent_detection())
             && s.detection_headroom.elapsed() >= s.detection_resume_delay_ms)
    {
        unsigned ceiling = 30;
        if (!busy && s.detection_cores == DetectionCores::Split)
        {
            ceiling = 60;
        }
        // Match recovery steps to the measured preview profiles.
        next = std::min(rate < 30 ? 30U : rate + 15, ceiling);
        if (next != rate)
        {
            s.detection_resume_delay_ms = 10000;
            s.detection_headroom.restart();
        }
    }
    if (s.speech_limit_detection)
        next = std::min(next, 15U);
    if (next != rate)
    {
        s.detection.set_rate_limit(next);
        if (next)
        {
            detection_overlay_timer_.start(next >= 30 ? 16 : 50);
        }
        else
        {
            detection_overlay_timer_.stop();
        }
        emit detectionOverlayChanged();
        emit changed();
    }
}

void QtVideoSession::update_detection()
{
    update_detection_budget();
    const auto detection = impl_->detection.snapshot();
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    const bool running = detection.active && impl_->detection.rate_limit() != 0;
    auto& s = *impl_;
    if (!running)
    {
        s.detection_recent_fps = 0;
        s.detection_fps_window.invalidate();
    }
    else if (!s.detection_fps_window.isValid())
    {
        s.detection_window_frames = detection.frames;
        s.detection_fps_window.start();
    }
    else if (s.detection_fps_window.elapsed() >= 1000)
    {
        const auto elapsed_ms = s.detection_fps_window.restart();
        s.detection_recent_fps = (detection.frames - s.detection_window_frames) * 1000.0
                                 / elapsed_ms;
        s.detection_window_frames = detection.frames;
        emit changed();
    }
    if (running && detection.usable)
    {
        impl_->roi.observe(detection.frames,
                           detection.frame_age_ms + detection.result_age_ms,
                           detection.boxes,
                           now_ms);
    }
    else
    {
        impl_->roi.unavailable();
    }
    const bool roi_ready = impl_->phase == "Playing" && running && detection.usable && !impl_->input->busy();
    const bool roi_busy = impl_->recording->active() || impl_->publisher->active();
    const auto region = impl_->roi.snapshot();
    const auto context = QStringLiteral("%1;roi=%2,%3,%4,%5")
                             .arg(impl_->source)
                             .arg(region.region.x, 0, 'f', 3)
                             .arg(region.region.y, 0, 'f', 3)
                             .arg(region.region.width, 0, 'f', 3)
                             .arg(region.region.height, 0, 'f', 3);
    if (region.entered > impl_->logged_entered)
    {
        impl_->event_log->append("roi_enter", region.entered, context);
    }
    if (region.left > impl_->logged_left)
    {
        impl_->event_log->append("roi_leave", region.entered, context);
    }
    impl_->logged_entered = region.entered;
    impl_->logged_left = region.left;
    impl_->roi_capture->update(region, roi_ready, roi_busy, now_ms);
    if (impl_->event_enabled && impl_->events && roi_ready)
    {
        const bool person = region.enabled ? region.occupied
            : std::any_of(detection.boxes.begin(), detection.boxes.end(),
                          [](const Detection& box) { return box.category == 0; });
        const bool motion = detection.motion.ready && !detection.motion.scene_change
                            && !detection.motion.regions.empty();
        const Detection* strong_person = nullptr;
        if (!region.enabled)
        {
            for (const Detection& box : detection.boxes)
            {
                if (box.category == 0 && box.score >= 0.80f &&
                    (!strong_person || box.score > strong_person->score))
                    strong_person = &box;
            }
        }
        impl_->events->observe(person, motion, detection.input_ns, strong_person);
    }
    const int poll_ms = running && (!impl_->manages_detection() || impl_->event_enabled) ? 33 : 100;
    if (timer_.interval() != poll_ms)
    {
        timer_.setInterval(poll_ms);
    }
    if (!detection.error.empty() && impl_->detection_error.isEmpty())
    {
        impl_->detection_error = QString::fromStdString(detection.error);
        detection_overlay_timer_.stop();
        impl_->detection.stop();
        emit detectionOverlayChanged();
        emit changed();
    }
}

bool QtVideoSession::poll_preview_bus()
{
    for (int count = 0; count < 32; ++count)
    {
        auto* message = gst_bus_pop(impl_->bus);
        if (!message)
        {
            break;
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            GError* error = nullptr;
            gchar* debug = nullptr;
            gst_message_parse_error(message, &error, &debug);
            const auto detail = QString::fromUtf8(error ? error->message : "GStreamer error");
            g_clear_error(&error);
            g_free(debug);
            gst_message_unref(message);
            fail(detail);
            return false;
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_LATENCY)
        {
            gst_bin_recalculate_latency(GST_BIN(impl_->pipeline));
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_STATE_CHANGED
            && GST_MESSAGE_SRC(message) == GST_OBJECT(impl_->pipeline))
        {
            GstState old_state;
            GstState new_state;
            GstState pending;
            gst_message_parse_state_changed(message, &old_state, &new_state, &pending);
            if (new_state == GST_STATE_PLAYING)
            {
                impl_->ever_playing = true;
                set_phase("Playing", "GPU 视频预览运行中");
            }
        }
        gst_message_unref(message);
    }
    return true;
}

void QtVideoSession::update_preview_progress()
{
    if (impl_->gate->failed)
    {
        fail("Qt/GStreamer GL context initialization failed");
        return;
    }
    const auto frames = impl_->frames->received.load();
    if (impl_->source == "network" && impl_->phase == "Playing" && frames > 0 && impl_->shared_video
        && impl_->shared_video->snapshot().audio_frames > 0)
    {
        impl_->network_recovery.progressed();
    }
    if (frames != impl_->last_frames)
    {
        impl_->last_frames = frames;
        impl_->progress.restart();
    }
    if ((impl_->phase == "Starting" && impl_->started.elapsed() > 10000)
        || (impl_->phase == "Playing" && impl_->progress.elapsed() > 5000))
    {
        fail("Video startup or frame progress timed out");
        return;
    }
    if (impl_->rate_timer.elapsed() >= 1000)
    {
        impl_->fps = 1000.0 * static_cast<double>(frames - impl_->rate_frames)
                     / static_cast<double>(impl_->rate_timer.restart());
        impl_->rate_frames = frames;
    }
    impl_->update_sink_stats();
    if (impl_->video_caps.isEmpty())
    {
        auto* pad = gst_element_get_static_pad(impl_->sink, "sink");
        auto* caps = gst_pad_get_current_caps(pad);
        if (caps)
        {
            auto* text = gst_caps_to_string(caps);
            impl_->video_caps = QString::fromUtf8(text);
            g_free(text);
            gst_caps_unref(caps);
        }
        gst_object_unref(pad);
    }
    // A statistics-only UI flip consumes a KMS refresh slot too. Keep the
    // 100-ms control/watchdog polling, but redraw idle DRM counters at 2 Hz.
    // The overlay uses its own refresh timer. Keep this cadence for status and metrics.
    if (impl_->detection.snapshot().active || !impl_->ui_notify_timer.isValid()
        || impl_->ui_notify_timer.elapsed()
               >= int(std::max(impl_->resource_counter_notify_ms, impl_->drm ? 500u : 100u)))
    {
        impl_->ui_notify_timer.restart();
        emit changed();
    }
}

void QtVideoSession::rotate()
{
    if (impl_->drm)
    {
        return;
    }
    impl_->rotation = (impl_->rotation + 90) % 360;
    emit changed();
}

void QtVideoSession::toggleMirror()
{
    if (impl_->drm)
    {
        return;
    }
    impl_->mirrored = !impl_->mirrored;
    emit changed();
}

QJsonObject QtVideoSession::report() const
{
    const auto queue = impl_->queue_observer.snapshot();
    const auto detection = impl_->detection.snapshot();
    const auto shared = impl_->shared_video ? impl_->shared_video->snapshot() : impl_->last_shared;
    const auto drm_preview = impl_->drm_preview.report();
    const auto publisher = impl_->publisher->report();
    auto encoder = impl_->publisher->shared_video_encoder();
    if (!encoder)
    {
        encoder = impl_->recording->shared_video_encoder();
    }
    if (!encoder) encoder = impl_->event_encoder;
    const auto encode = encoder ? encoder->progress() : SharedEncoderProgress{};
    const auto interaction = impl_->interaction->report();
    const auto audio = impl_->audio->report();
    QString scaler = "none";
    if (impl_->drm)
    {
        scaler = "DRM display plane";
    }
    else if (RKROBOT_UI_K7 && impl_->source == "camera")
    {
        scaler = "Single-FD DMA-BUF -> RGA -> DMA heap -> GL; CPU mapping denied";
    }
    return {
        {"preview_queue",
         QJsonObject{{"input_frames", qint64(queue.input)},
                     {"output_frames", qint64(queue.output)},
                     {"overrun_events", qint64(queue.overruns)},
                     {"pending_buffers", int(queue.pending)},
                     {"not_forwarded_or_inflight",
                      qint64(queue.input >= queue.output ? queue.input - queue.output : 0)},
                     {"scope",
                      "queue boundary observations; overruns are events, not exact frame drops; "
                      "unforwarded includes pending/stop flush"}}},
        {"drm_preview", drm_preview},
        {"drm_remote",
         impl_->drm && unified_atomic_display() ? impl_->drm_preview.mirror_report()
                                                : impl_->remote.report()},
        {"preview_backend", impl_->drm ? "drm" : "texture"},
        {"control_poll_ms", 100},
        {"idle_counter_notify_ms",
         int(std::max(impl_->resource_counter_notify_ms, impl_->drm ? 500u : 100u))},
        {"source_aspect", video_aspect()},
        {"network", impl_->network_report(shared)},
        {"snapshot", impl_->snapshot->report()},
        {"detection", impl_->detection_report(detection)},
        {"recording", impl_->recording->report()},
        {"source_instances", static_cast<int>(impl_->source_instances)},
        {"tasks", impl_->tasks->report()},
        {"network_bridge_latency_ms",
         static_cast<double>(shared.delivery_latency_ns) / GST_MSECOND},
        {"shared_video_frames", static_cast<qint64>(shared.frames)},
        {"camera_pool",
         QJsonObject{{"sequence_gaps", static_cast<double>(shared.capture_sequence_gaps)},
                     {"capture_frames", static_cast<double>(shared.capture_frames)},
                     {"dequeue_wait_us", static_cast<double>(shared.capture_wait_us)},
                     {"buffers", qint64(shared.capture_pool_size)},
                     {"leased_peak", qint64(shared.capture_leased_peak)},
                     {"dequeue_wait_max_us", qint64(shared.capture_wait_max_us)}}},
        {"camera_rate",
         QJsonObject{{"in", static_cast<qint64>(shared.native_frames)},
                     {"out", static_cast<qint64>(shared.rate_output_frames)},
                     {"drop", static_cast<qint64>(shared.rate_dropped_frames)}}},
        {"shared_video_subscribers", static_cast<int>(shared.subscribers)},
        {"shared_ordered_delivery",
         QJsonObject{{"overflows", static_cast<qint64>(shared.ordered_queue_overflows)},
                     {"video_peak_buffers", static_cast<qint64>(shared.ordered_video_peak)},
                     {"audio_peak_buffers", static_cast<qint64>(shared.ordered_audio_peak)}}},
        {"shared_video_delivery_errors", static_cast<qint64>(shared.delivery_errors)},
        {"source", impl_->source},
        {"camera_profile", QString::fromStdString(impl_->camera_profile_name)},
        {"qt_version", qVersion()},
        {"ever_playing", impl_->ever_playing},
        {"received_frames", static_cast<qint64>(received_frames())},
        {"rendered_frames", static_cast<qint64>(rendered_frames())},
        {"preview_elapsed_ms",
         impl_->presentations->active ? impl_->started.elapsed() : impl_->preview_elapsed_ms},
        {"qt_window_swaps", static_cast<qint64>(impl_->presentations->swaps.load())},
        {"qt_longest_swap_gap_ms", impl_->presentations->longest_gap_us.load() / 1000.0},
        {"qt_swap_scope",
         "window presentations, including UI/overlay updates; not unique camera frames"},
        {"dropped_frames", static_cast<qint64>(dropped_frames())},
        {"rate_dropped_frames", static_cast<qint64>(impl_->rate_dropped)},
        {"rate_duplicated_frames", static_cast<qint64>(impl_->rate_duplicated)},
        {"preview_rate_limit", static_cast<int>(impl_->preview_rate_limit)},
        {"preview_scaler", scaler},
        {"camera_format_restored", impl_->camera_format_restored},
        {"errors", impl_->errors},
        {"publisher", publisher},
        {"shared_encoder",
         QJsonObject{{"active", bool(encoder)},
                     {"input_frames", static_cast<qint64>(encode.input.frames)},
                     {"output_frames", static_cast<qint64>(encode.output.frames)}}},
        {"audio_playback", audio},
        {"interaction", interaction},
        {"roi", QJsonObject::fromVariantMap(roi())},
        {"roi_capture", impl_->roi_capture->report()},
        {"event_log", impl_->event_log->report()},
        {"event_recording", QJsonObject::fromVariantMap(event_recording())},
        {"preferences", impl_->preferences->report()},
        {"shared_audio_subscribers", static_cast<int>(shared.audio_subscribers)},
        {"last_error", impl_->last_error},
        {"video_caps", impl_->video_caps},
        {"gl_vendor", impl_->vendor},
        {"gl_renderer", impl_->renderer},
        {"gl_version", impl_->version},
        {"zero_copy_verified", false},
        {"preview_dma_frames", static_cast<qint64>(impl_->rga_dma_frames)},
        {"preview_rga_mean_ms",
         impl_->rga_dma_frames ? impl_->rga_total_us / 1000.0 / impl_->rga_dma_frames : 0},
        {"preview_cpu_map_attempts", static_cast<qint64>(impl_->preview_cpu_map_attempts)},
        {"preview_no_cpu_copy",
         impl_->drm ? drm_preview.value("dma_frames").toDouble() > 0
                          && drm_preview.value("cpu_map_attempts").toDouble() == 0
                          && drm_preview.value("rejected_buffers").toDouble() == 0
                    : impl_->source == "camera" && impl_->rga_dma_frames > 0
                          && impl_->preview_cpu_map_attempts == 0},
        {"preview_dma_scope",
         "application preview path only; excludes recording, snapshots, AI and driver internals"},
        {"validation_scope", "pipeline state and sink counters; visual acceptance is separate"},
        {"passed",
         impl_->ever_playing && impl_->rendered > 0 && impl_->errors == 0
             && impl_->recording->phase() != "Error" && impl_->snapshot->phase() != "Error"
             && publisher.value("errors").toInt() == 0
             && audio.value("error").toString().isEmpty()
             && detection.error.empty() && impl_->detection_error.isEmpty()}};
}

QString QtVideoSession::phase() const
{
    return impl_->phase;
}

QString QtVideoSession::detail() const
{
    return impl_->detail;
}

QString QtVideoSession::source() const
{
    return impl_->source;
}

qulonglong QtVideoSession::received_frames() const
{
    return impl_->frames->received.load();
}

qulonglong QtVideoSession::rendered_frames() const
{
    return impl_->rendered;
}

qulonglong QtVideoSession::dropped_frames() const
{
    return impl_->dropped;
}

double QtVideoSession::video_fps() const
{
    return impl_->fps;
}

int QtVideoSession::rotation() const
{
    return impl_->rotation;
}

bool QtVideoSession::mirrored() const
{
    return impl_->mirrored;
}
} // namespace rkrobot

namespace rkrobot
{
void QtVideoSession::configure_detection(QString model, QString cores, QString preprocessing)
{
    if ((cores != "core0" && cores != "core1" && cores != "dual" && cores != "split")
        || (preprocessing != "auto" && preprocessing != "rga" && preprocessing != "software"))
    {
        throw std::invalid_argument("Invalid detection cores or preprocessing");
    }
    impl_->detection_core_name = cores;
    impl_->detection_cores = cores == "split"   ? DetectionCores::Split
                             : cores == "dual"    ? DetectionCores::Dual
                             : cores == "core1" ? DetectionCores::Core1
                                                : DetectionCores::Core0;
    impl_->detection_preprocessing = std::move(preprocessing);
    impl_->detection_model = std::move(model);
}

void QtVideoSession::toggleDetection()
{
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.unavailable();
    if (detecting())
    {
        impl_->detection.stop();
    }
    else
    {
        impl_->detection_error.clear();
        try
        {
            if (impl_->phase != "Playing" || !impl_->shared_video)
            {
                throw std::runtime_error("Start preview before detection");
            }
            const QFileInfo model(impl_->detection_model);
            if (!model.isAbsolute() || !model.isFile())
            {
                throw std::runtime_error(
                    "YOLO26 model missing: use --detect-model /absolute/path/model.rknn");
            }
            const auto input = impl_->shared_video->snapshot();
            // The 1080p60 work profile sustains more inference with software preprocessing
            // under concurrent encoding; keep explicit RGA selection available for comparison.
            const bool use_rga = impl_->detection_preprocessing == "rga"
                                 || (impl_->detection_preprocessing == "auto"
                                     && !impl_->concurrent_detection() && input.width < 3840);
            impl_->detection_media_busy = impl_->recording->active() || impl_->publisher->active();
            impl_->detection_capture_gaps = input.capture_sequence_gaps;
            impl_->detection_pressure_events = 0;
            impl_->detection_recent_fps = 0;
            impl_->detection_fps_window.invalidate();
            impl_->detection_resume_delay_ms = 10000;
            impl_->detection_headroom.start();
            impl_->detection.start(impl_->shared_video,
                                   model.absoluteFilePath().toStdString(),
                                   impl_->detection_cores,
                                   use_rga,
                                   impl_->manages_detection()
                                       ? std::optional<unsigned>(impl_->initial_detection_rate())
                                       : std::nullopt);
        }
        catch (const std::exception& error)
        {
            impl_->detection_error = QString::fromUtf8(error.what());
        }
    }
    if (detecting() && impl_->detection.rate_limit())
    {
        detection_overlay_timer_.start(16);
    }
    else
    {
        detection_overlay_timer_.stop();
    }
    emit detectionOverlayChanged();
    emit changed();
}

bool QtVideoSession::independentVision() const
{
    return managedPanel();
}

bool QtVideoSession::detecting() const
{
    return impl_->detection.snapshot().active;
}

QString QtVideoSession::detection_detail() const
{
    if (!impl_->detection_error.isEmpty())
    {
        return impl_->detection_error;
    }
    const auto stats = impl_->detection.snapshot();
    if (!stats.error.empty())
    {
        return QString::fromStdString(stats.error);
    }
    if (!stats.active)
    {
        return managedPanel() ? QStringLiteral("本地框已隐藏 · 后台感知独立运行") : QStringLiteral("YOLO26 / NPU 待机");
    }
    if (!impl_->detection.rate_limit())
    {
        return impl_->detection_media_busy
                   ? QStringLiteral("NPU 暂停 · 录像或推流结束后恢复")
                   : QStringLiteral("NPU 暂停 · 等待采集稳定");
    }
    if (!stats.ready)
    {
        return QStringLiteral("正在加载 YOLO26 模型…");
    }
    if (!stats.usable)
    {
        return stats.frames ? QStringLiteral("感知失效 · 检测结果已过期")
                            : QStringLiteral("等待第一帧检测结果…");
    }
    if (impl_->concurrent_detection() && impl_->detection.rate_limit() < 30)
    {
        return QStringLiteral("作业感知降载 · NPU %1 FPS · 目标上限 %2 FPS")
            .arg(impl_->detection_recent_fps, 0, 'f', 1)
            .arg(impl_->detection.rate_limit());
    }
    const auto persons = std::count_if(stats.boxes.begin(), stats.boxes.end(),
        [](const Detection& box) { return box.category == 0; });
    const auto motion = stats.motion.scene_change ? QStringLiteral("画面调整中")
                        : !stats.motion.ready ? QStringLiteral("运动检测准备中")
                        : (stats.motion.regions.empty() ? QStringLiteral("暂无运动") : QStringLiteral("检测到运动"));
    return QStringLiteral("NPU %1 FPS · 行人 %2 · %3")
        .arg(impl_->detection_recent_fps, 0, 'f', 1).arg(persons).arg(motion);
}

bool QtVideoSession::motion_debug() const
{
    return motion_debug_;
}

void QtVideoSession::set_motion_debug(bool enabled)
{
    motion_debug_ = enabled;
    emit changed();
}

QVariantList QtVideoSession::detections() const
{
    QVariantList result;
    const auto aligned_time = impl_->drm ? impl_->drm_preview.presented_input_ns() : 0;
    const auto boxes = impl_->detection.display_boxes(aligned_time);
    for (const auto& box : boxes)
    {
        if (box.category != 0)
            continue;
        result.push_back(QVariantMap{{"x", box.x},
                                     {"y", box.y},
                                     {"w", box.width},
                                     {"h", box.height},
                                     {"score", box.score},
                                     {"label", QStringLiteral("行人")}});
    }
    const auto snapshot = impl_->detection.snapshot();
    const auto& motion = snapshot.motion;
    const auto distance = aligned_time >= motion.input_ns ? aligned_time - motion.input_ns
                                                         : motion.input_ns - aligned_time;
    if (snapshot.usable && motion.ready && !motion.scene_change
        && (!aligned_time || distance <= 250'000'000))
    {
        for (const auto& region : motion.regions)
        {
            const bool covered = std::any_of(boxes.begin(), boxes.end(), [&](const Detection& box)
            {
                const float width = std::max(0.f, std::min(region.x + region.width, box.x + box.width)
                                                  - std::max(region.x, box.x));
                const float height = std::max(0.f, std::min(region.y + region.height, box.y + box.height)
                                                   - std::max(region.y, box.y));
                return width * height >= .6f * region.width * region.height;
            });
            if (!covered)
            {
                result.push_back(QVariantMap{{"x", region.x}, {"y", region.y},
                    {"w", region.width}, {"h", region.height}, {"motion", true},
                    {"label", QStringLiteral("运动区域")}});
            }
        }
    }
    return result;
}
} // namespace rkrobot

namespace rkrobot
{
void QtVideoSession::configure_snapshot(QString directory)
{
    impl_->snapshot->configure(std::move(directory));
}

QObject* QtVideoSession::snapshot() const
{
    return impl_->snapshot.get();
}

void QtVideoSession::takeSnapshot()
{
    impl_->tasks->submit(TaskKind::Snapshot);
}

void QtVideoSession::begin_snapshot_task()
{
    impl_->snapshot->start(impl_->phase == "Playing" ? impl_->shared_video : nullptr);
}
} // namespace rkrobot

namespace rkrobot
{
} // namespace rkrobot

namespace rkrobot
{
void QtVideoSession::configure_network(QString endpoint)
{
    configure_network(std::move(endpoint), SrtTiming::PreservePts);
}

void QtVideoSession::configure_network(QString endpoint, SrtTiming timing)
{
    if (impl_->pipeline || impl_->shared_video || impl_->network_recovery.waiting()
        || impl_->source != "network")
    {
        throw std::logic_error("Network settings require an idle network source");
    }
    StreamOptions options;
    options.direction = StreamDirection::Pull;
    options.capture.input =
        RKROBOT_UI_K7 ? RecordingInput::K7Imx415 : RecordingInput::HostSynthetic;
    options.endpoint = endpoint.toStdString();
    const auto protocol = validate_stream_options(options);
    if (timing != SrtTiming::RecoverFromPcr && timing != SrtTiming::PreservePts)
    {
        throw std::invalid_argument("Invalid SRT timing policy");
    }
    if (timing == SrtTiming::PreservePts && protocol != StreamProtocol::Srt)
    {
        throw std::invalid_argument("PTS timing requires SRT input");
    }
    impl_->network = std::move(options);
    impl_->network_timing = timing;
}

double QtVideoSession::video_aspect() const
{
    const auto state = impl_->shared_video ? impl_->shared_video->snapshot() : impl_->last_shared;
    return state.width > 0 && state.height > 0 ? double(state.width) / state.height : 16.0 / 9.0;
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::input() const
{
    return impl_->input.get();
}

QString QtVideoSession::network_endpoint() const
{
    return impl_->network ? QString::fromStdString(impl_->network->endpoint) : QString{};
}

void QtVideoSession::configure_source(QString source, QString endpoint)
{
    if (impl_->drm && !impl_->automatic_display && source != "camera")
    {
        throw std::invalid_argument("DRM 直显版当前仅支持相机；网络输入请使用桌面版");
    }
    if (impl_->recording->active() || impl_->snapshot->active() || impl_->publisher->active())
    {
        throw std::logic_error("请先停止推流并完成录像或抓拍，再切换输入");
    }
    if (source != "camera" && source != "test" && source != "network")
    {
        throw std::invalid_argument("未知输入类型");
    }
    std::optional<StreamOptions> network;
    if (source == "network")
    {
        StreamOptions options;
        options.direction = StreamDirection::Pull;
        options.capture.input =
            RKROBOT_UI_K7 ? RecordingInput::K7Imx415 : RecordingInput::HostSynthetic;
        options.endpoint = endpoint.toStdString();
        validate_stream_options(options);
        network = std::move(options);
    }
    stop();
    if (!impl_->camera_format_restored || impl_->shared_video)
    {
        throw std::runtime_error("原输入未能释放，切换已取消");
    }
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.set_enabled(false);
    impl_->source = std::move(source);
    if (impl_->drm != impl_->use_direct_display())
    {
        impl_->replace_sink(impl_->use_direct_display());
    }
    if (network)
    {
        impl_->network = std::move(network);
        impl_->network_timing = validate_stream_options(*impl_->network) == StreamProtocol::Srt
                                    ? SrtTiming::PreservePts
                                    : SrtTiming::RecoverFromPcr;
    }
    impl_->last_shared = {};
    impl_->recording->set_camera(impl_->source == "camera");
    emit changed();
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::publisher() const
{
    return impl_->publisher.get();
}

void QtVideoSession::startPublishing(QString endpoint, int bitrate, int gop, bool microphone)
{
    impl_->tasks->submit(
        TaskKind::Publishing,
        {{"endpoint", endpoint}, {"bitrate", bitrate}, {"gop", gop}, {"microphone", microphone}});
}

void QtVideoSession::begin_publishing_task(QString endpoint, int bitrate, int gop, bool microphone)
{
    if (impl_->publisher->externally_managed())
    {
        impl_->publisher->reject(QStringLiteral("推流由后台服务管理，请勿重复启动"));
        return;
    }

    if (recording_playback_active() || recording_export_active())
    {
        impl_->publisher->reject(QStringLiteral("请先结束录像回放或导出，再启动推流"));
        return;
    }
    if (impl_->source == "network" || impl_->phase != "Playing" || impl_->input->busy()
        || (impl_->recording->active() && !concurrent_encoding_allowed()))
    {
        impl_->publisher->reject(
            QStringLiteral("请先启动本地预览；并发录像与推流支持720p/30、1080p/30、1080p/60和4K/60"));
        return;
    }
    if (bitrate < 100000 || bitrate > 20000000 || gop < 1 || gop > 300)
    {
        impl_->publisher->reject(QStringLiteral("码率需为 100000–20000000 bps，GOP 需为 1–300"));
        return;
    }
    const bool use_microphone = microphone && impl_->source == "camera";
    auto audio = impl_->recording->shared_audio(use_microphone);
    try
    {
        auto encoder = impl_->event_encoder ? impl_->event_encoder : impl_->recording->shared_video_encoder();
        if (encoder
            && (encoder->bitrate() != static_cast<unsigned>(bitrate)
                || encoder->gop() != static_cast<unsigned>(gop)))
        {
            impl_->publisher->reject(
                QStringLiteral("60fps共享编码：请将推流码率设为%1、GOP设为%2，或先停止录像")
                    .arg(encoder->bitrate())
                    .arg(encoder->gop()));
            return;
        }
        update_detection_budget(true);
        if (!encoder && uses_shared_video_encoder())
        {
            encoder = std::make_shared<SharedVideoEncoder>(impl_->shared_video, bitrate, gop, SharedVideoEncoder::configured_codec());
        }
        impl_->publisher->start(impl_->shared_video,
                                std::move(endpoint),
                                bitrate,
                                gop,
                                use_microphone,
                                std::move(audio),
                                std::move(encoder));
        update_detection_budget();
    }
    catch (const std::exception& error)
    {
        impl_->publisher->reject(QString::fromUtf8(error.what()));
    }
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::audio() const
{
    return impl_->audio.get();
}

void QtVideoSession::toggleNetworkAudio()
{
    if (impl_->audio->active())
    {
        impl_->audio->stop();
        return;
    }
    if (recording_playback_active() || recording_export_active())
    {
        return; // No AEC: avoid routing speaker output back into commands.
    }
    if (impl_->source == "network" && impl_->phase == "Playing" && !impl_->input->busy())
    {
        impl_->audio->start(impl_->shared_video);
    }
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::interaction() const
{
    return impl_->interaction.get();
}


void QtVideoSession::set_fixed_detection_rate(unsigned fps)
{
    impl_->fixed_detection_rate = true;
    limit_detection(fps);
}

void QtVideoSession::limit_detection(unsigned fps)
{
    if (impl_->manages_detection())
    {
        // Speech must not reopen the valve while 4K60 is encoding.
        const bool limit = fps < 30;
        if (impl_->speech_limit_detection != limit)
        {
            impl_->speech_limit_detection = limit;
            impl_->detection_headroom.start();
            impl_->detection_resume_delay_ms = limit ? 10000 : 3000;
            update_detection_budget();
        }
        return;
    }
    impl_->detection.set_rate_limit(fps);
    detection_overlay_timer_.setInterval(16);
}
} // namespace rkrobot

namespace rkrobot
{
} // namespace rkrobot

namespace rkrobot
{
QVariantMap QtVideoSession::roi() const
{
    const auto state = impl_->roi.snapshot();
    return {{"enabled", state.enabled},
            {"occupied", state.occupied},
            {"phase", QString::fromStdString(state.phase)},
            {"x", state.region.x},
            {"y", state.region.y},
            {"w", state.region.width},
            {"h", state.region.height},
            {"people", state.people},
            {"entered", static_cast<qulonglong>(state.entered)},
            {"left", static_cast<qulonglong>(state.left)},
            {"enter_ms", 500},
            {"leave_ms", 800},
            {"maximum_age_ms", 500}};
}

bool QtVideoSession::configureRoi(double x, double y, double width, double height)
{
    if (!impl_->roi.configure({x, y, width, height}))
    {
        return false;
    }
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    emit changed();
    return true;
}

void QtVideoSession::toggleRoi()
{
    impl_->roi_capture->arm(false, impl_->roi.snapshot().entered);
    impl_->roi.set_enabled(!impl_->roi.snapshot().enabled);
    emit changed();
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::roi_capture() const
{
    return impl_->roi_capture.get();
}

bool QtVideoSession::toggleRoiCapture()
{
    const auto region = impl_->roi.snapshot();
    const bool enable = !impl_->roi_capture->enabled();
    if (enable
        && (!region.enabled || !detecting() || impl_->phase != "Playing" || impl_->input->busy()))
    {
        return false;
    }
    impl_->roi_capture->arm(enable, region.entered);
    return true;
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::event_log() const
{
    return impl_->event_log.get();
}

void QtVideoSession::configure_event_log(QString path)
{
    impl_->event_log->configure(std::move(path));
}
} // namespace rkrobot

namespace rkrobot
{
QObject* QtVideoSession::preferences() const
{
    return impl_->preferences.get();
}

void QtVideoSession::configure_preferences(QString path,
                                           const PreferenceLoad& initial,
                                           bool enabled)
{
    if (impl_->phase != "Idle" || impl_->shared_video
        || !validate_preferences(initial.values) || initial.values.source != impl_->source)
    {
        throw std::logic_error("Preferences require a matching idle input");
    }
    if (impl_->source == "network" && initial.values.input_url != network_endpoint())
    {
        throw std::logic_error("Preferences require a matching network endpoint");
    }
    impl_->roi.configure(initial.values.roi);
    configure_camera_profile(initial.values.camera_profile);
    impl_->rotation = initial.values.rotation;
    impl_->mirrored = initial.values.mirrored;
    if (impl_->automatic_display)
    {
        impl_->render_effects = impl_->rotation != 0 || impl_->mirrored;
        if (impl_->drm != impl_->use_direct_display())
        {
            impl_->replace_sink(impl_->use_direct_display());
        }
    }
    impl_->preferences->configure(std::move(path), initial, enabled);
    emit changed();
}

bool QtVideoSession::savePreferences(QString publish_url, int bitrate, int gop)
{
    if (impl_->input->busy() || impl_->phase == "Starting" || impl_->phase == "Error")
    {
        impl_->preferences->reject_input();
        return false;
    }
    UserPreferences current;
    current.source = impl_->source;
    current.camera_profile = camera_profile_name();
    current.input_url = impl_->source == "network" ? network_endpoint() : QString{};
    current.publish_url = std::move(publish_url);
    current.bitrate = bitrate;
    current.gop = gop;
    current.roi = impl_->roi.snapshot().region;
    current.rotation = impl_->rotation;
    current.mirrored = impl_->mirrored;
    return impl_->preferences->save(std::move(current));
}
} // namespace rkrobot

namespace rkrobot
{
bool QtVideoSession::direct_display() const
{
    return impl_->drm;
}

bool QtVideoSession::rendering_selectable() const
{
    return impl_->automatic_display;
}

bool QtVideoSession::selectRendering(bool effects)
{
    if (!impl_->automatic_display || impl_->source != "camera")
    {
        return false;
    }
    if (impl_->recording->active() || impl_->snapshot->active() || impl_->publisher->active()
        || impl_->input->busy() || detecting())
    {
        impl_->detail = "请先停止录像、推流、抓拍或检测，再调整显示模式";
        emit changed();
        return false;
    }
    const bool restart = impl_->pipeline != nullptr;
    stop();
    try
    {
        if (!impl_->camera_format_restored || impl_->shared_video)
        {
            throw std::runtime_error("原预览未能释放，显示切换已取消");
        }
        impl_->render_effects = effects;
        if (!effects)
        {
            impl_->rotation = 0;
            impl_->mirrored = false;
        }
        impl_->replace_sink(impl_->use_direct_display());
        emit changed();
        if (restart)
        {
            start();
        }
        return impl_->phase != "Error";
    }
    catch (const std::exception& error)
    {
        fail(QString::fromUtf8(error.what()));
        return false;
    }
}
} // namespace rkrobot

namespace rkrobot
{
QRectF QtVideoSession::display_rect() const
{
    return impl_->drm_preview.display_rect();
}
} // namespace rkrobot

namespace rkrobot
{
bool QtVideoSession::uses_shared_video_encoder() const
{
    return impl_->source == "camera" && camera_profile(impl_->camera_profile_name).fps == 60;
}

bool QtVideoSession::concurrent_encoding_allowed() const
{
    return impl_->source == "test"
           || (impl_->source == "camera"
               && (impl_->camera_profile_name == "720p" || impl_->camera_profile_name == "1080p"
                   || uses_shared_video_encoder()));
}
} // namespace rkrobot

namespace rkrobot
{
qulonglong QtVideoSession::source_generation() const
{
    return impl_->source_instances;
}

void QtVideoSession::enable_frequency_guard()
{
    impl_->tasks->enable_frequency_guard();
}

void QtVideoSession::configure_resource_reader(std::function<ResourceSample()> reader)
{
    impl_->tasks->configure_resource_reader(std::move(reader));
}

void QtVideoSession::apply_resource_limits(unsigned counter_notify_ms)
{
    impl_->resource_counter_notify_ms = counter_notify_ms;
}

void QtVideoSession::configure_task_journal(QString path)
{
    impl_->tasks->configure_journal(std::move(path));
}

void QtVideoSession::configure_task_dds(QString key, QString address, QString peer, QString service)
{
    impl_->tasks->configure_dds(
        std::move(key), std::move(address), std::move(peer), std::move(service));
}

QString QtVideoSession::submit_media_task(TaskKind kind, QJsonObject parameters, QString request_id)
{
    return impl_->tasks->submit(kind, std::move(parameters), std::move(request_id));
}

QString QtVideoSession::stop_media_task(TaskKind kind)
{
    return impl_->tasks->stop(kind);
}

QJsonObject QtVideoSession::task_report() const
{
    return impl_->tasks->report();
}

std::string QtVideoSession::task_dispatch(const std::string& body, const std::string& epoch)
{
    return impl_->tasks->dispatch(body, epoch);
}
} // namespace rkrobot
