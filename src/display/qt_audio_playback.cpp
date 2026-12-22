#include "audio_output.hpp"
#include "speaker_reference.hpp"
#include "qt_audio_playback.hpp"
#include "shared_video_source.hpp"
#include "media_diagnostics.hpp"
#include <QElapsedTimer>
#include <gst/gst.h>
#include <atomic>
#include <stdexcept>

namespace rkrobot
{
struct QtAudioPlayback::Impl
{
    AudioOutputConfig output{audio_output_config()};
    GstElement* pipeline{};
    GstBus* bus{};
    std::shared_ptr<SharedVideoSource> source;
    std::atomic<qulonglong> buffers{0};
    qulonglong previous{};
    QString detail{QStringLiteral("网络声音关闭")};
    QString error;
    QElapsedTimer progress;

    static GstPadProbeReturn observe(GstPad*, GstPadProbeInfo* info, gpointer data)
    {
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            ++static_cast<Impl*>(data)->buffers;
        }
        return GST_PAD_PROBE_OK;
    }
};

QtAudioPlayback::QtAudioPlayback(QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
}

QtAudioPlayback::~QtAudioPlayback()
{
    stop();
}

void QtAudioPlayback::start(std::shared_ptr<SharedVideoSource> source)
{
    if (active())
    {
        return;
    }
    impl_->error.clear();
    impl_->buffers = 0;
    impl_->previous = 0;
    try
    {
        if (!source || !source->network())
        {
            throw std::logic_error("Playback requires shared network PCM");
        }
        GError* error = nullptr;
        const auto graph =
            std::string("appsrc name=microphone ! queue max-size-buffers=16 max-size-bytes=48000 "
                        "max-size-time=500000000 leaky=downstream ! ")
            + impl_->output.graph("speaker", "rk3576-network");
        impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error)
        {
            g_clear_error(&error);
            throw std::runtime_error("Network audio playback plugins unavailable");
        }
        if (!impl_->pipeline)
        {
            throw std::runtime_error("Cannot create network playback pipeline");
        }
        source->attach_audio(impl_->pipeline);
        impl_->source = std::move(source);
        impl_->bus = gst_element_get_bus(impl_->pipeline);
        auto* sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "speaker");
        auto* pad = gst_element_get_static_pad(sink, "sink");
        if (impl_->output.backend == AudioBackend::Alsa)
            SpeakerTap::attach(pad);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, Impl::observe, impl_.get(), nullptr);
        gst_object_unref(pad);
        gst_object_unref(sink);
        if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("Network audio output unavailable");
        }
        impl_->progress.start();
        impl_->detail = QStringLiteral("网络声音开启 · 音量25%");
    }
    catch (const std::exception& error)
    {
        const auto message = QString::fromUtf8(error.what());
        stop();
        impl_->error = message;
        impl_->detail = message;
    }
    emit changed();
}

void QtAudioPlayback::stop()
{
    if (impl_->pipeline)
    {
        gst_element_set_state(impl_->pipeline, GST_STATE_NULL);
    }
    if (impl_->bus)
    {
        gst_object_unref(impl_->bus);
        impl_->bus = nullptr;
    }
    if (impl_->pipeline)
    {
        gst_object_unref(impl_->pipeline);
        impl_->pipeline = nullptr;
    }
    impl_->source.reset();
    impl_->detail = QStringLiteral("网络声音关闭");
    emit changed();
}

void QtAudioPlayback::poll()
{
    if (!impl_->pipeline)
    {
        return;
    }
    QString failure;
    for (unsigned i = 0; i < 32; ++i)
    {
        auto* message = gst_bus_pop(impl_->bus);
        if (!message)
        {
            break;
        }
        const auto type = GST_MESSAGE_TYPE(message);
        if (type == GST_MESSAGE_ERROR)
        {
            const auto diagnostic = media_diagnostic(message);
            failure = QStringLiteral("音频输出失败：%1 / %2")
                          .arg(QString::fromStdString(diagnostic.factory))
                          .arg(diagnostic.code);
        }
        if (type == GST_MESSAGE_EOS)
        {
            failure = QStringLiteral("网络音频提前结束");
        }
        if (type == GST_MESSAGE_LATENCY)
        {
            gst_bin_recalculate_latency(GST_BIN(impl_->pipeline));
        }
        gst_message_unref(message);
    }
    const auto count = impl_->buffers.load();
    if (count != impl_->previous)
    {
        impl_->previous = count;
        impl_->progress.restart();
    }
    if (impl_->progress.elapsed() > 5000)
    {
        failure = QStringLiteral("网络音频输出超时");
    }
    if (!failure.isEmpty())
    {
        stop();
        impl_->error = failure;
        impl_->detail = failure;
    }
    emit changed();
}

bool QtAudioPlayback::active() const
{
    return impl_->pipeline != nullptr;
}

QString QtAudioPlayback::detail() const
{
    return impl_->detail;
}

QJsonObject QtAudioPlayback::report() const
{
    return {{"active", active()},
            {"error", impl_->error},
            {"detail", detail()},
            {"submitted_pcm_buffers", static_cast<qint64>(impl_->buffers.load())},
            {"volume", 0.25},
            {"sink", impl_->output.factory()},
            {"device", QString::fromStdString(impl_->output.device)},
            {"clock", "GstSystemClock"}};
}
} // namespace rkrobot
