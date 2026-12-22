#include "qt_publish_controller.hpp"
#include <QFile>
#include <chrono>
#include "media_stream.hpp"
#include "publish_recovery.hpp"
#include "shared_audio_source.hpp"
#include "shared_video_source.hpp"
#include "shared_video_encoder.hpp"
#include <QUuid>
#include <stdexcept>

namespace rkrobot
{
namespace
{
std::uint64_t session_now_ms()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

} // namespace

struct QtPublishController::Impl
{
    QString phase{"Idle"};
    QString detail;
    std::uint64_t next_counter_notification{};
    std::uint64_t counter_notifications{};
    Operation operation;
    std::unique_ptr<RecoveringPublish> stream;
    PublishRecoveryStatus recovery;
    std::shared_ptr<SharedAudioSource> audio;
    std::shared_ptr<SharedVideoEncoder> encoder;
    bool shared_video_encoding{false};
    unsigned encoding_bitrate{};
    StreamSnapshot last;
    unsigned failures{0};
    unsigned bitrate{0};
    unsigned gop{30};
    bool microphone{false};
    // Legacy field: reuse of an external MIC owner (listener or peer media task).
    bool shared_listener_audio{false};
    bool audio_owner_reused{false};
};

QtPublishController::QtPublishController(QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    impl_->operation.epoch = QUuid::createUuid().toString(QUuid::Id128).toStdString();
}

QtPublishController::~QtPublishController()
{
    shutdown();
}

void QtPublishController::start(std::shared_ptr<SharedVideoSource> source,
                                QString endpoint,
                                unsigned bitrate,
                                unsigned gop,
                                bool microphone,
                                std::shared_ptr<SharedAudioSource> audio,
                                std::shared_ptr<SharedVideoEncoder> encoder)
{
    if (active())
    {
        return;
    }
    impl_->audio_owner_reused = false;
    try
    {
        if (!source)
        {
            throw std::runtime_error("请先启动本地预览");
        }
        impl_->encoder = std::move(encoder);
        impl_->shared_video_encoding = static_cast<bool>(impl_->encoder);
        impl_->encoding_bitrate = impl_->encoder ? impl_->encoder->bitrate() : 0;
        StreamOptions options;
        options.continuous = true;
        options.graceful_stop = true;
        options.endpoint = endpoint.toStdString();
        options.capture.input =
            source->camera() ? RecordingInput::K7Imx415 : RecordingInput::HostSynthetic;
        options.capture.video_bitrate_bps = bitrate;
        options.capture.video_gop = gop;
        validate_stream_options(options); // Before opening audio or attaching consumers.
        impl_->bitrate = bitrate;
        impl_->gop = gop;
        impl_->microphone = microphone && source->camera();
        impl_->shared_listener_audio = impl_->microphone && static_cast<bool>(audio);
        impl_->last = {};
        if (audio && audio->microphone() != impl_->microphone)
        {
            throw std::invalid_argument("Shared audio mode mismatch");
        }
        impl_->audio_owner_reused = static_cast<bool>(audio);
        impl_->audio = audio ? std::move(audio)
                             : std::make_shared<SharedAudioSource>(
                                   impl_->microphone, impl_->microphone);
        options.capture.shared_audio = impl_->audio;
        options.capture.shared_encoder = impl_->encoder;
        options.capture.shared_video = std::move(source);
        impl_->recovery = {};
        impl_->stream =
            std::make_unique<RecoveringPublish>(std::move(options),
                                                [](const StreamOptions& attempt)
                                                {
                                                    return std::make_unique<GstStream>(attempt);
                                                });
        ++impl_->operation.task;
        ++impl_->operation.generation;
        if (!impl_->stream->start(impl_->operation, Spec{}))
        {
            throw std::runtime_error("推流启动申请被拒绝");
        }
        impl_->phase = "Starting";
        impl_->detail = QStringLiteral("正在建立 H.265 / AAC 推流");
    }
    catch (const std::exception& error)
    {
        impl_->stream.reset();
        impl_->audio.reset();
        impl_->encoder.reset();
        ++impl_->failures;
        impl_->phase = "Error";
        impl_->detail = QString::fromUtf8(error.what());
    }
    emit changed();
}

void QtPublishController::reject(QString detail)
{
    if (!active())
    {
        ++impl_->failures;
        impl_->phase = "Error";
        impl_->detail = std::move(detail);
        emit changed();
    }
}

void QtPublishController::poll()
{
    const auto previous_phase = impl_->phase;
    const auto previous_detail = impl_->detail;
    if (!impl_->stream)
    {
        return;
    }
    try
    {
        if (impl_->encoder)
        {
            impl_->encoder->check();
        }
        impl_->audio->check();
        bool done = false;
        for (const auto& event : impl_->stream->poll())
        {
            if (!(event.operation == impl_->operation))
            {
                continue;
            }
            if (event.kind == EventKind::Started)
            {
                if (impl_->phase != "Stopping")
                {
                    impl_->phase = "Publishing";
                }
                impl_->detail = QStringLiteral("本地编码及发送链路运行中；接收端显示需另行确认");
            }
            else if (event.kind != EventKind::Finalizing)
            {
                done = true;
                if (event.kind != EventKind::Stopped)
                {
                    ++impl_->failures;
                }
                impl_->phase = event.kind == EventKind::Stopped ? "Stopped" : "Error";
                impl_->detail = event.kind == EventKind::Stopped
                                    ? QStringLiteral("推流已停止")
                                    : QString::fromStdString(event.detail);
            }
        }
        impl_->last = impl_->stream->snapshot();
        impl_->recovery = impl_->stream->recovery_status();
        if (!done && impl_->phase != "Stopping")
        {
            const auto& phase = impl_->recovery.phase;
            impl_->phase = QString::fromStdString(phase);
            if (phase == "Recovering")
            {
                impl_->detail = QStringLiteral("网络推流中断，等待有限次数重连；可随时停止");
            }
            else if (phase == "Starting" && impl_->recovery.attempts > 1)
            {
                impl_->detail = QStringLiteral("正在重建发送链路；接收端恢复需另行确认");
            }
            else if (phase == "Publishing")
            {
                impl_->detail = QStringLiteral("本地编码及发送链路运行中；接收端显示需另行确认");
            }
        }
        if (done)
        {
            impl_->stream.reset();
            impl_->audio.reset();
            impl_->encoder.reset();
        }
    }
    catch (const std::exception& error)
    {
        impl_->stream.reset();
        impl_->audio.reset();
        impl_->encoder.reset();
        ++impl_->failures;
        impl_->phase = "Error";
        impl_->detail = QString::fromUtf8(error.what());
    }
    const auto now = session_now_ms();
    // Poll media control at 100 ms, but do not force a Qt/KMS UI commit for
    // every counter update. State and error transitions remain immediate.
    if (impl_->phase != previous_phase || impl_->detail != previous_detail
        || now >= impl_->next_counter_notification)
    {
        impl_->next_counter_notification = now + 500;
        ++impl_->counter_notifications;
        emit changed();
    }
}

void QtPublishController::stop()
{
    if (!impl_->stream || !active())
    {
        return;
    }
    impl_->stream->cancel(impl_->operation);
    impl_->phase = "Stopping";
    impl_->detail = QStringLiteral("正在停止并释放发送链路…");
    emit changed();
}

void QtPublishController::shutdown()
{
    if (impl_->stream)
    {
        impl_->stream->cancel(impl_->operation);
        impl_->stream.reset(); // Cancel and join before releasing shared audio.
        impl_->audio.reset();
        impl_->encoder.reset();
        impl_->phase = "Stopped";
        impl_->detail = QStringLiteral("推流已停止");
        emit changed();
    }
}

bool QtPublishController::externally_managed() const
{
    return qEnvironmentVariableIsSet("RKROBOT_UPLINK_MANAGED");
}

bool QtPublishController::active() const
{
    return impl_->phase == "Starting" || impl_->phase == "Publishing" || impl_->phase == "Stopping"
           || impl_->phase == "Recovering";
}

QString QtPublishController::phase() const
{
    return impl_->phase;
}


QString QtPublishController::detail() const
{
    return impl_->detail;
}

qulonglong QtPublishController::video_buffers() const
{
    return impl_->last.video_buffers;
}

qulonglong QtPublishController::audio_buffers() const
{
    return impl_->last.audio_buffers;
}

QJsonObject QtPublishController::report() const
{
    return {
        {"externally_managed", externally_managed()},
        {"shared_listener_audio", impl_->shared_listener_audio},
        {"counter_notify_ms", 500},
        {"counter_notifications", static_cast<qint64>(impl_->counter_notifications)},
        {"errors", static_cast<int>(impl_->failures)},
        {"phase", phase()},
        {"detail", detail()},
        {"active", active()},
        {"video_buffers", static_cast<qint64>(video_buffers())},
        {"audio_buffers", static_cast<qint64>(audio_buffers())},
        {"transport_buffers", static_cast<qint64>(impl_->last.transport_buffers)},
        {"stop_drained", impl_->last.stop_drained},
        {"stop_detail", QString::fromStdString(impl_->last.stop_detail)},
        {"tail_settled", impl_->last.tail_settled},
        {"timestamp_errors", static_cast<qint64>(impl_->last.timestamp_errors)},
        {"bitrate_bps", static_cast<int>(impl_->bitrate)},
        {"gop", static_cast<int>(impl_->gop)},
        {"microphone", impl_->microphone},
        {"audio_owner_reused", impl_->audio_owner_reused},
        {"shared_video_encoding", impl_->shared_video_encoding},
        {"encoding_bitrate", static_cast<int>(impl_->encoding_bitrate)},
        {"continuous", true},
        {"attempts", static_cast<int>(impl_->recovery.attempts)},
        {"retries", static_cast<int>(impl_->recovery.retries)},
        {"last_recovery_error",
         QJsonObject{
             {"factory", QString::fromStdString(impl_->recovery.last_failure.factory)},
             {"domain", QString::fromStdString(impl_->recovery.last_failure.domain)},
             {"code", impl_->recovery.last_failure.code},
             {"encoded_queue_limit",
              impl_->recovery.last_failure.reason == MediaFailureReason::EncodedConsumerQueueLimit},
             {"pcm_queue_limit",
              impl_->recovery.last_failure.reason == MediaFailureReason::PcmConsumerQueueLimit},
             {"raw_queue_limit",
              impl_->recovery.last_failure.reason == MediaFailureReason::RawConsumerQueueLimit}}},
        {"attempt_generation", static_cast<qint64>(impl_->recovery.attempt_generation)},
        {"ignored_events", static_cast<qint64>(impl_->recovery.ignored_events)}};
}

std::shared_ptr<SharedAudioSource> QtPublishController::shared_audio(bool microphone) const
{
    return active() && impl_->audio && impl_->microphone == microphone ? impl_->audio : nullptr;
}

std::shared_ptr<SharedVideoEncoder> QtPublishController::shared_video_encoder() const
{
    return active() ? impl_->encoder : nullptr;
}

unsigned QtPublishController::encoding_bitrate() const
{
    return impl_->bitrate;
}

unsigned QtPublishController::encoding_gop() const
{
    return impl_->gop;
}
} // namespace rkrobot

namespace rkrobot
{
bool QtPublishController::task_settled() const
{
    return !impl_->stream;
}
} // namespace rkrobot
