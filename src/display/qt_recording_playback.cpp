#include "audio_output.hpp"
#include "speaker_reference.hpp"
#include "qt_recording_playback.hpp"
#include "media_diagnostics.hpp"
#include <QElapsedTimer>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRunnable>
#include <gst/gst.h>
#include <atomic>
#include <mutex>
#include <stdexcept>

namespace rkrobot
{
namespace
{
struct PlayGate
{
    explicit PlayGate(GstElement* pipeline, GstElement* sink)
        : pipeline(GST_ELEMENT(gst_object_ref(pipeline))),
          sink(sink)
    {
    }

    ~PlayGate()
    {
        gst_object_unref(pipeline);
    }

    std::mutex mutex;
    bool cancelled{false};
    std::atomic<bool> failed{false};
    GstElement* pipeline;
    GstElement* sink;
};

class StartPlayback final : public QRunnable
{
  public:
    explicit StartPlayback(std::shared_ptr<PlayGate> gate)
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
        // qmlglsink must publish Qt's GL context before upstream GstGL starts.
        gate_->failed =
            gst_element_set_state(gate_->sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE
            || gst_element_set_state(gate_->pipeline, GST_STATE_PLAYING)
                   == GST_STATE_CHANGE_FAILURE;
    }

  private:
    std::shared_ptr<PlayGate> gate_;
};

GstPadProbeReturn count_buffer(GstPad*, GstPadProbeInfo* info, gpointer data)
{
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
    {
        ++*static_cast<std::atomic<std::uint64_t>*>(data);
    }
    return GST_PAD_PROBE_OK;
}
} // namespace

struct QtRecordingPlayback::Impl
{
    QPointer<QQuickWindow> window;
    QPointer<QQuickItem> item;
    QString phase{"Idle"}, detail, artifact;
    AudioOutputConfig output{audio_output_config()};
    bool audio_track{true};
    GstElement* pipeline{};
    GstElement* sink{}; // Borrowed from pipeline.
    GstBus* bus{};
    std::shared_ptr<PlayGate> gate;
    std::shared_ptr<RecordingOpenRequest> request;
    std::shared_ptr<RecordingFile> file;
    std::atomic<std::uint64_t> video{0}, audio{0};
    std::uint64_t previous{};
    qint64 position{}, duration{};
    QElapsedTimer elapsed, progress;
};

QtRecordingPlayback::QtRecordingPlayback(QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    timer_.setInterval(50);
    connect(&timer_, &QTimer::timeout, this, &QtRecordingPlayback::poll);
}

QtRecordingPlayback::~QtRecordingPlayback()
{
    release();
}

void QtRecordingPlayback::attach(QQuickWindow* window, QQuickItem* item)
{
    impl_->window = window;
    impl_->item = item;
    if (item)
    {
        connect(item,
                &QObject::destroyed,
                this,
                [this]
                {
                    stop();
                });
    }
}

void QtRecordingPlayback::begin(QString artifact,
                                std::shared_ptr<RecordingOpenRequest> request,
                                bool audio)
{
    release();
    impl_->artifact = std::move(artifact);
    impl_->video = impl_->audio = 0;
    impl_->previous = 0;
    impl_->position = impl_->duration = 0;
    impl_->request = std::move(request);
    if (!impl_->request || !impl_->window || !impl_->item)
    {
        reject(QStringLiteral("回放入口不可用或目录任务繁忙，请刷新后重试"));
        return;
    }
    impl_->audio_track = audio;
    impl_->phase = "Opening";
    impl_->detail = QStringLiteral("正在核对并打开录像");
    impl_->elapsed.start();
    timer_.start();
    emit changed();
}

void QtRecordingPlayback::start_graph()
{
    GError* error = nullptr;
    std::string graph =
        "fdsrc name=input ! qtdemux name=demux "
        "demux.video_0 ! queue max-size-buffers=8 max-size-bytes=0 max-size-time=0 ! "
        // Select the parser from the MP4 track, independent of the live encoder.
        "parsebin ! mppvideodec ! glupload ! glcolorconvert ! "
        "video/x-raw(memory:GLMemory),format=RGBA ! qmlglsink name=video sync=true "
        "qos=false max-lateness=-1 ";
    if (impl_->audio_track)
    {
        graph += std::string(
                     "demux.audio_0 ! queue max-size-buffers=32 max-size-bytes=0 max-size-time=0 ! "
                     "aacparse ! faad ! ")
                 + impl_->output.graph("speaker", "rk3576-recording");
    }
    impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
    if (error || !impl_->pipeline)
    {
        const std::string reason =
            error ? error->message : "Recording playback plugins unavailable";
        g_clear_error(&error);
        throw std::runtime_error(reason);
    }
    auto* input = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "input");
    g_object_set(input, "fd", impl_->file->descriptor(), nullptr);
    gst_object_unref(input);
    for (const auto* name : {"video", "speaker"})
    {
        if (std::string(name) == "speaker" && !impl_->audio_track)
        {
            continue;
        }
        auto* element = gst_bin_get_by_name(GST_BIN(impl_->pipeline), name);
        auto* pad = gst_element_get_static_pad(element, "sink");
        auto* counter = std::string(name) == "video" ? &impl_->video : &impl_->audio;
        if (std::string(name) == "speaker" && impl_->output.backend == AudioBackend::Alsa)
            SpeakerTap::attach(pad);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buffer, counter, nullptr);
        gst_object_unref(pad);
        if (std::string(name) == "video")
        {
            impl_->sink = element;
            g_object_set(element, "widget", impl_->item.data(), nullptr);
        }
        gst_object_unref(element);
    }
    auto* clock = gst_system_clock_obtain();
    gst_pipeline_use_clock(GST_PIPELINE(impl_->pipeline), clock);
    gst_object_unref(clock);
    impl_->bus = gst_element_get_bus(impl_->pipeline);
    impl_->gate = std::make_shared<PlayGate>(impl_->pipeline, impl_->sink);
    impl_->phase = "Starting";
    impl_->detail = QStringLiteral("正在启动硬件解码回放");
    impl_->progress.start();
    impl_->window->scheduleRenderJob(new StartPlayback(impl_->gate),
                                     QQuickWindow::BeforeSynchronizingStage);
    impl_->window->update();
}

void QtRecordingPlayback::release()
{
    timer_.stop();
    if (impl_->request)
    {
        impl_->request->cancel();
        impl_->request.reset();
    }
    if (impl_->gate)
    {
        std::lock_guard<std::mutex> lock(impl_->gate->mutex);
        impl_->gate->cancelled = true;
    }
    if (impl_->pipeline)
    {
        gst_element_set_state(impl_->pipeline, GST_STATE_NULL);
        if (impl_->sink)
        {
            g_object_set(impl_->sink, "widget", nullptr, nullptr);
        }
        if (impl_->bus)
        {
            gst_object_unref(impl_->bus);
        }
        gst_object_unref(impl_->pipeline);
    }
    impl_->pipeline = impl_->sink = nullptr;
    impl_->bus = nullptr;
    impl_->gate.reset();
    impl_->file.reset();
}

void QtRecordingPlayback::finish(QString phase, QString detail)
{
    release();
    impl_->phase = std::move(phase);
    impl_->detail = std::move(detail);
    emit changed();
}

void QtRecordingPlayback::reject(QString detail)
{
    finish("Error", std::move(detail));
}

void QtRecordingPlayback::stop()
{
    if (active())
    {
        finish("Stopped", QStringLiteral("回放已停止"));
    }
}

void QtRecordingPlayback::poll()
{
    if (impl_->request)
    {
        auto result = impl_->request->take();
        if (!result)
        {
            if (impl_->elapsed.elapsed() > 5000)
            {
                reject(QStringLiteral("打开录像超时，请检查存储设备"));
            }
            return;
        }
        impl_->request.reset();
        if (!result->file)
        {
            reject(QStringLiteral("录像缺失、已变化或索引不可用，请刷新目录"));
            return;
        }
        impl_->file = std::move(result->file);
        try
        {
            start_graph();
        }
        catch (const std::exception& error)
        {
            qWarning("Recording playback start failed: %s", error.what());
            reject(QStringLiteral("回放组件不可用"));
        }
        emit changed();
        return;
    }
    if (!impl_->pipeline)
    {
        return;
    }
    if (!impl_->file->unchanged())
    {
        reject(QStringLiteral("录像内容在回放期间发生变化，已停止"));
        return;
    }
    if (impl_->gate->failed)
    {
        reject(QStringLiteral("回放启动失败，请检查显示与音频输出"));
        return;
    }
    bool ended = false;
    QString error;
    for (unsigned i = 0; i < 32; ++i)
    {
        auto* message = gst_bus_pop(impl_->bus);
        if (!message)
        {
            break;
        }
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR)
        {
            const auto diagnostic = media_diagnostic(message);
            error = QStringLiteral("录像回放失败：%1 / %2")
                        .arg(QString::fromStdString(diagnostic.factory))
                        .arg(diagnostic.code);
        }
        ended |= GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_LATENCY)
        {
            gst_bin_recalculate_latency(GST_BIN(impl_->pipeline));
        }
        gst_message_unref(message);
    }
    gint64 value{};
    if (gst_element_query_position(impl_->pipeline, GST_FORMAT_TIME, &value) && value >= 0)
    {
        impl_->position = value / GST_MSECOND;
    }
    if (gst_element_query_duration(impl_->pipeline, GST_FORMAT_TIME, &value) && value >= 0)
    {
        impl_->duration = value / GST_MSECOND;
    }
    if (!error.isEmpty())
    {
        reject(error);
        return;
    }
    if (ended)
    {
        if (impl_->video == 0 || impl_->audio == 0)
        {
            reject(QStringLiteral("录像缺少可播放的音视频轨道"));
        }
        else
        {
            finish("Completed", QStringLiteral("录像播放结束"));
        }
        return;
    }
    const auto count = impl_->video.load() + impl_->audio.load();
    if (count != impl_->previous)
    {
        impl_->previous = count;
        impl_->progress.restart();
        impl_->phase = "Playing";
        impl_->detail = QStringLiteral("录像回放中 · 音量25%");
    }
    if (impl_->progress.elapsed() > 5000)
    {
        reject(QStringLiteral("录像回放无进度，已停止"));
        return;
    }
    emit changed();
}

bool QtRecordingPlayback::active() const
{
    return impl_->phase == "Opening" || impl_->phase == "Starting" || impl_->phase == "Playing";
}

QString QtRecordingPlayback::phase() const
{
    return impl_->phase;
}

QString QtRecordingPlayback::detail() const
{
    return impl_->detail;
}

QString QtRecordingPlayback::artifact() const
{
    return impl_->artifact;
}

qint64 QtRecordingPlayback::position_ms() const
{
    return impl_->position;
}

qint64 QtRecordingPlayback::duration_ms() const
{
    return impl_->duration;
}

QJsonObject QtRecordingPlayback::report() const
{
    return {{"phase", phase()},
            {"artifact", artifact()},
            {"detail", detail()},
            {"active", active()},
            {"position_ms", position_ms()},
            {"duration_ms", duration_ms()},
            {"video_buffers", qint64(impl_->video.load())},
            {"audio_buffers", qint64(impl_->audio.load())},
            {"decoder", "mppvideodec"},
            {"audio_sink", impl_->audio_track ? impl_->output.factory() : "disabled"},
            {"audio_device", QString::fromStdString(impl_->output.device)},
            {"file_open", bool(impl_->file)}};
}
} // namespace rkrobot
