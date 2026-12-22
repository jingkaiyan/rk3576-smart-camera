#include "qt_recording_controller.hpp"
#include "media_recorder.hpp"
#include "recording_catalog.hpp"
#include "qt_recording_playback.hpp"
#include "qt_recording_export.hpp"
#include "shared_audio_source.hpp"
#include "shared_video_source.hpp"
#include "shared_video_encoder.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QUuid>
#include <QJsonArray>
#include <sys/stat.h>
#include <thread>
#include <stdexcept>

namespace rkrobot
{
namespace
{
QVariantList catalog_rows(const RecordingCatalogSnapshot& storage)
{
    QVariantList rows;
    for (const auto& entry : storage.recent)
    {
        rows.push_back(QVariantMap{{"artifact", QString::fromStdString(entry.artifact)},
                                   {"status", QString::fromStdString(entry.status)},
                                   {"bytes", QVariant::fromValue<qulonglong>(entry.bytes)},
                                   {"savedMs", QVariant::fromValue<qlonglong>(entry.saved_ms)}});
    }
    return rows;
}
} // namespace

struct QtRecordingController::Impl
{
    bool continuous{false};
    unsigned segment_seconds{30};
    RecordingRetentionPolicy retention;
    bool camera{false};
    bool microphone{true};
    bool network{false};
    // Legacy field: reuse of an external MIC owner (listener or peer media task).
    bool shared_listener_audio{false};
    bool audio_owner_reused{false};
    QString directory;
    std::uint64_t storage_budget{2ull * 1024 * 1024 * 1024};
    QString phase{"Idle"};
    QString detail;
    QString failure_reason;
    QString artifact;
    QString delete_target, delete_notice;
    unsigned completed{0};
    Operation operation;
    std::unique_ptr<GstRecorder> recorder;
    std::unique_ptr<RecordingCatalog> catalog;
    std::unique_ptr<QtRecordingPlayback> playback;
    std::unique_ptr<QtRecordingExport> exporter;
    std::uint64_t catalog_revision{UINT64_MAX};
    std::shared_ptr<SharedAudioSource> audio;
    std::shared_ptr<SharedVideoEncoder> encoder;
    bool shared_video_encoding{false};
    unsigned encoding_bitrate{};
    unsigned encoding_gop{30};
    QElapsedTimer elapsed;
    RecordingSnapshot last;
    SharedAudioDeliverySnapshot last_audio_delivery;

    void release_audio()
    {
        if (audio)
        {
            last_audio_delivery = audio->delivery();
        }
        audio.reset();
    }
};

QtRecordingController::QtRecordingController(bool camera, QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    impl_->camera = camera;
    impl_->playback = std::make_unique<QtRecordingPlayback>(this);
    impl_->exporter = std::make_unique<QtRecordingExport>(
        QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../qt-exports"), this);
    impl_->directory =
        QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../qt-recordings");
    impl_->operation.epoch = QUuid::createUuid().toString(QUuid::Id128).toStdString();
}

QtRecordingController::~QtRecordingController()
{
    shutdown();
}

QtRecordingPlayback* QtRecordingController::playback_controller() const
{
    return impl_->playback.get();
}

QObject* QtRecordingController::playback() const
{
    return impl_->playback.get();
}

void QtRecordingController::play(QString artifact)
{
    if (impl_->exporter->active())
    {
        impl_->playback->reject(QStringLiteral("请先等待导出完成或取消导出"));
        return;
    }
    if (!impl_->delete_target.isEmpty())
    {
        cancel_delete();
    }
    if (active() || !impl_->catalog)
    {
        impl_->playback->reject(QStringLiteral("请先结束录像并刷新目录"));
        return;
    }
    impl_->playback->begin(artifact, impl_->catalog->open_committed(artifact.toStdString()));
}

QtRecordingExport* QtRecordingController::export_controller() const
{
    return impl_->exporter.get();
}

QObject* QtRecordingController::exporter() const
{
    return impl_->exporter.get();
}

void QtRecordingController::export_recording(QString artifact, QString directory)
{
    if (impl_->exporter->active())
    {
        return;
    }
    if (active() || impl_->playback->active() || !impl_->catalog || catalog_busy())
    {
        impl_->exporter->reject(QStringLiteral("请先结束录像或回放，并等待目录更新完成"), artifact);
        return;
    }
    if (!impl_->delete_target.isEmpty())
    {
        cancel_delete();
    }
    impl_->exporter->begin(
        artifact, std::move(directory), impl_->catalog->open_committed(artifact.toStdString()));
}

QString QtRecordingController::delete_target() const
{
    return impl_->delete_target;
}

QString QtRecordingController::delete_status() const
{
    if (!impl_->delete_notice.isEmpty())
    {
        return impl_->delete_notice;
    }
    if (!impl_->catalog)
    {
        return QStringLiteral("删除前会再次核对文件，正在使用的录像不可删除");
    }
    const auto state = impl_->catalog->snapshot();
    if (state.delete_phase == "Completed")
    {
        return QStringLiteral("录像已删除，目录已更新");
    }
    if (state.delete_phase == "Deleting")
    {
        return QStringLiteral("正在删除录像…");
    }
    if (state.delete_phase == "Pending" || state.pending_deletions)
    {
        return QStringLiteral("删除待恢复，已保留删除记录，请检查存储并刷新");
    }
    if (state.delete_phase == "Rejected")
    {
        if (state.delete_reason == "reader_busy" || state.delete_reason == "writer_busy")
        {
            return QStringLiteral("录像正在使用，请先结束回放或录制");
        }
        if (state.delete_reason == "not_indexed")
        {
            return QStringLiteral("文件未登记，未执行删除");
        }
        if (state.delete_reason == "identity_changed" || state.delete_reason == "missing_or_unsafe")
        {
            return QStringLiteral("文件缺失或已变化，未执行删除，请刷新目录");
        }
        if (state.delete_reason == "marker_exists")
        {
            return QStringLiteral("发现待检查的隔离文件，未执行删除");
        }
        return QStringLiteral("存储或索引不可用，删除未完成，请检查后刷新");
    }
    return QStringLiteral("删除前会再次核对文件，正在使用的录像不可删除");
}

bool QtRecordingController::request_delete(QString artifact)
{
    impl_->delete_target.clear();
    impl_->delete_notice.clear();
    if (active() || impl_->playback->active() || impl_->exporter->active())
    {
        impl_->delete_notice = QStringLiteral("请先结束录像、回放或导出，再删除文件");
    }
    else if (!impl_->catalog || catalog_busy())
    {
        impl_->delete_notice = QStringLiteral("目录正在更新，请稍后重试");
    }
    else
    {
        const auto state = impl_->catalog->snapshot();
        for (const auto& entry : state.recent)
        {
            if (entry.status == "Ready" && QString::fromStdString(entry.artifact) == artifact)
            {
                impl_->delete_target = std::move(artifact);
                break;
            }
        }
        if (impl_->delete_target.isEmpty())
        {
            impl_->delete_notice = QStringLiteral("请先刷新目录并选择核对通过的录像");
        }
    }
    emit changed();
    return !impl_->delete_target.isEmpty();
}

void QtRecordingController::cancel_delete()
{
    impl_->delete_target.clear();
    impl_->delete_notice = QStringLiteral("已取消删除");
    emit changed();
}

bool QtRecordingController::confirm_delete()
{
    const auto target = impl_->delete_target;
    impl_->delete_target.clear();
    impl_->delete_notice.clear();
    const bool accepted = !target.isEmpty() && !active() && !impl_->playback->active()
                          && !impl_->exporter->active() && impl_->catalog
                          && impl_->catalog->remove_committed(target.toStdString());
    if (!accepted)
    {
        impl_->delete_notice = QStringLiteral("目录或录像正在使用，未执行删除，请重新选择");
    }
    emit changed();
    return accepted;
}

void QtRecordingController::configure(QString directory,
                                      bool microphone,
                                      std::uint64_t budget_bytes)
{
    if (active())
    {
        return;
    }
    impl_->audio_owner_reused = false;
    if (budget_bytes < 64u * 1024 * 1024 || budget_bytes > 1024ull * 1024 * 1024 * 1024)
    {
        throw std::invalid_argument("Recording budget must be 64MiB..1TiB");
    }
    impl_->storage_budget = budget_bytes;
    if (!directory.isEmpty())
    {
        const auto next = QDir::cleanPath(std::move(directory));
        if (next != impl_->directory)
        {
            impl_->delete_target.clear();
            impl_->delete_notice.clear();
            impl_->playback->stop();
            impl_->exporter->cancel();
            impl_->catalog.reset();
            impl_->directory = next;
            impl_->retention.enabled = false; // A new directory requires fresh deletion consent.
        }
    }
    impl_->microphone = microphone;
    refresh_recordings();
    emit changed();
}

void QtRecordingController::refresh_recordings()
{
    const auto previous = impl_->catalog ? impl_->catalog->snapshot() : RecordingCatalogSnapshot{};
    if (!impl_->catalog || (!previous.worker_available && previous.pending == 0))
    {
        impl_->catalog.reset();
        impl_->catalog = std::make_unique<RecordingCatalog>(impl_->directory.toStdString());
        impl_->catalog_revision = UINT64_MAX;
    }
    else
    {
        impl_->catalog->refresh();
    }
}

bool QtRecordingController::catalog_needs_attention() const
{
    if (!impl_->catalog)
    {
        return false;
    }
    const auto state = impl_->catalog->snapshot();
    if (state.phase == "Error")
    {
        return true;
    }
    // Active/finalizing recordings legitimately have partials and publication gaps.
    // Show inventory warnings after the corresponding metadata work has settled.
    if (active() || state.pending)
    {
        return false;
    }
    return state.missing || state.changed || state.orphan || state.partial || state.unsafe
           || state.pending_deletions || state.scan_truncated || state.dropped;
}

QString QtRecordingController::catalog_status() const
{
    if (!impl_->catalog)
    {
        return QStringLiteral("尚未核对录像目录");
    }
    const auto state = impl_->catalog->snapshot();
    if (state.phase == "Starting")
    {
        return QStringLiteral("正在核对录像目录");
    }
    if (catalog_needs_attention())
    {
        return QStringLiteral("录像目录存在待检查文件");
    }
    if (state.pending)
    {
        return QStringLiteral("正在核对录像目录");
    }
    return QStringLiteral("录像目录已核对：%1个文件").arg(state.ready);
}

QVariantList QtRecordingController::recent_recordings() const
{
    if (!impl_->catalog)
    {
        return {};
    }
    return catalog_rows(impl_->catalog->snapshot());
}

unsigned QtRecordingController::catalog_page() const
{
    return impl_->catalog ? impl_->catalog->snapshot().page_number : 1;
}

bool QtRecordingController::catalog_has_next() const
{
    if (!impl_->catalog)
    {
        return false;
    }
    const auto state = impl_->catalog->snapshot();
    return state.phase == "Ready" && !state.next_page_after.empty()
           && state.page_number < RecordingCatalog::entry_limit;
}

bool QtRecordingController::catalog_busy() const
{
    if (!impl_->catalog)
    {
        return false;
    }
    const auto state = impl_->catalog->snapshot();
    return state.phase == "Starting" || state.pending != 0;
}

bool QtRecordingController::next_recordings()
{
    return impl_->catalog && impl_->catalog->next_page();
}

bool QtRecordingController::previous_recordings()
{
    return impl_->catalog && impl_->catalog->previous_page();
}

bool QtRecordingController::first_recordings()
{
    return impl_->catalog && impl_->catalog->first_page();
}

void QtRecordingController::start(std::shared_ptr<SharedVideoSource> source,
                                  std::shared_ptr<SharedAudioSource> audio,
                                  std::shared_ptr<SharedVideoEncoder> encoder)
{
    if (active())
    {
        return;
    }
    if (impl_->exporter->active())
    {
        reject(QStringLiteral("请先等待导出完成或取消导出"));
        return;
    }
    if (impl_->catalog && impl_->catalog->snapshot().delete_phase == "Deleting")
    {
        reject(QStringLiteral("目录正在删除录像，请稍后再开始录制"));
        return;
    }
    impl_->shared_video_encoding = static_cast<bool>(encoder);
    impl_->encoding_bitrate =
        encoder ? encoder->bitrate() : (source ? source->recording_bitrate() : 0);
    impl_->encoding_gop = encoder ? encoder->gop() : 30;
    impl_->artifact.clear();
    impl_->failure_reason.clear();
    impl_->last = {};
    impl_->last_audio_delivery = {};
    impl_->audio_owner_reused = false;
    impl_->phase = "Starting";
    impl_->detail.clear();
    emit changed();
    try
    {
        if (!source || source->camera() != impl_->camera)
        {
            throw std::runtime_error("recording source mismatch");
        }
        if (!QDir::isAbsolutePath(impl_->directory) || !QDir().mkpath(impl_->directory)
            || ::chmod(impl_->directory.toLocal8Bit().constData(), 0700) != 0)
        {
            impl_->failure_reason = "storage_unavailable";
            throw std::runtime_error("private recording directory unavailable");
        }
        refresh_recordings();
        const bool network = source->network();
        impl_->shared_listener_audio = !network && microphone() && static_cast<bool>(audio);
        impl_->network = network;
        // Network audio belongs to the existing decode owner; never open MIC.
        // No microphone is opened during preview. It starts only on this action.
        if (!network)
        {
            if (audio && audio->microphone() != microphone())
            {
                throw std::invalid_argument("Shared audio mode mismatch");
            }
            impl_->audio_owner_reused = static_cast<bool>(audio);
            impl_->audio = audio ? std::move(audio)
                                 : std::make_shared<SharedAudioSource>(
                                       microphone(), microphone());
        }
        impl_->encoder = std::move(encoder);
        impl_->shared_video_encoding = static_cast<bool>(impl_->encoder);
        impl_->encoding_bitrate =
            impl_->encoder ? impl_->encoder->bitrate() : source->recording_bitrate();
        RecorderOptions options;
        options.storage.directory_bytes = impl_->storage_budget;
        options.storage.reserve_bytes = 64u * 1024 * 1024;
        if (impl_->continuous)
        {
            options.segment_ms = impl_->segment_seconds * 1000;
            auto retention = impl_->retention;
            retention.storage = options.storage;
            auto* catalog = impl_->catalog.get();
            options.segment_maintenance = [catalog, retention](bool next, const std::string& name)
            {
                return catalog->maintain(retention, next, name);
            };
        }
        options.retain_failed_partials = false;
        options.capture.input =
            source->nv12() ? RecordingInput::K7Imx415 : RecordingInput::HostSynthetic;
        options.capture.network_audio = network;
        options.capture.video_bitrate_bps = impl_->encoding_bitrate;
        options.capture.video_gop = impl_->encoding_gop;
        options.capture.shared_video = std::move(source);
        options.capture.shared_audio = impl_->audio;
        options.capture.shared_encoder = impl_->encoder;
        impl_->recorder = std::make_unique<GstRecorder>(impl_->directory.toStdString(), options);
        ++impl_->operation.task;
        ++impl_->operation.generation;
        const Spec spec = options.capture.input == RecordingInput::K7Imx415 ? Spec{15, 24, 20000}
                                                                            : Spec{600, 1000, 0};
        if (!impl_->recorder->start(impl_->operation, spec))
        {
            throw std::runtime_error("recorder rejected start");
        }
        impl_->elapsed.start();
    }
    catch (const std::exception& error)
    {
        impl_->recorder.reset();
        impl_->release_audio();
        impl_->encoder.reset();
        impl_->phase = "Error";
        impl_->detail = QString::fromUtf8(error.what());
        if (impl_->failure_reason.isEmpty())
        {
            impl_->failure_reason = "backend_failure";
        }
        emit changed();
    }
}

bool QtRecordingController::set_recording_policy(
    bool continuous, unsigned seconds, bool retention, unsigned files, unsigned days)
{
    if (active() || impl_->playback->active() || impl_->exporter->active() || seconds < 1
        || seconds > 3600 || files < 2 || files > 1000 || days > 365 || (retention && !continuous))
    {
        return false;
    }
    impl_->continuous = continuous;
    impl_->segment_seconds = seconds;
    impl_->retention.enabled = retention;
    impl_->retention.keep_files = files;
    impl_->retention.max_age_seconds = std::uint64_t(days) * 86400;
    emit changed();
    return true;
}

bool QtRecordingController::continuous() const
{
    return impl_->continuous;
}

unsigned QtRecordingController::segment_seconds() const
{
    return impl_->segment_seconds;
}

bool QtRecordingController::retention_enabled() const
{
    return impl_->retention.enabled;
}

unsigned QtRecordingController::retention_files() const
{
    return impl_->retention.keep_files;
}

unsigned QtRecordingController::retention_days() const
{
    return impl_->retention.max_age_seconds / 86400;
}

QString QtRecordingController::recording_policy_status() const
{
    return impl_->continuous
               ? QStringLiteral("连续分段：%1秒/关键帧 · 已保存%2段 · %3")
                     .arg(impl_->segment_seconds)
                     .arg(impl_->last.segments_completed)
                     .arg(impl_->retention.enabled ? QStringLiteral("循环清理已授权")
                                                   : QStringLiteral("保留全部，空间不足即停止"))
               : QStringLiteral("单段录像：最长20秒 · 自动清理关闭");
}

void QtRecordingController::stop()
{
    if (impl_->recorder && (impl_->phase == "Recording" || impl_->phase == "Starting")
        && impl_->recorder->stop(impl_->operation))
    {
        impl_->phase = "Finalizing";
        emit changed();
    }
}

void QtRecordingController::poll()
{
    if (impl_->catalog)
    {
        const auto state = impl_->catalog->snapshot();
        if (state.revision != impl_->catalog_revision)
        {
            impl_->catalog_revision = state.revision;
            emit changed();
        }
    }
    if (!impl_->recorder)
    {
        return;
    }
    try
    {
        if (impl_->encoder)
        {
            impl_->encoder->check();
        }
        if (impl_->audio)
        {
            impl_->audio->check();
        }
    }
    catch (const std::exception& error)
    {
        impl_->recorder->cancel(impl_->operation);
        impl_->last = impl_->recorder->snapshot();
        impl_->recorder.reset();
        impl_->release_audio();
        impl_->encoder.reset();
        impl_->phase = "Error";
        impl_->detail = QString::fromUtf8(error.what());
        if (impl_->failure_reason.isEmpty())
        {
            impl_->failure_reason = "backend_failure";
        }
        emit changed();
        return;
    }
    bool terminal = false;
    for (const auto& event : impl_->recorder->poll())
    {
        if (!(event.operation == impl_->operation))
        {
            continue;
        }
        switch (event.kind)
        {
        case EventKind::Started:
            impl_->phase = "Recording";
            break;
        case EventKind::Finalizing:
            impl_->phase = "Finalizing";
            break;
        case EventKind::Completed:
            terminal = true;
            impl_->phase = event.committed ? "Completed" : "Error";
            if (event.committed)
            {
                ++impl_->completed;
                impl_->artifact = QString::fromStdString(event.artifact);
                if (!impl_->continuous)
                {
                    impl_->catalog->index_committed(event.artifact);
                }
            }
            break;
        case EventKind::Stopped:
        case EventKind::Failed:
            terminal = true;
            impl_->phase = "Error";
            break;
        }
        impl_->detail = QString::fromStdString(event.detail);
        emit changed();
    }
    impl_->last = impl_->recorder->snapshot();
    if (terminal)
    {
        impl_->failure_reason = QString::fromStdString(impl_->last.failure_reason);
        if (impl_->phase == "Error" && impl_->failure_reason.isEmpty())
        {
            impl_->failure_reason = "backend_failure";
        }
        emit changed();
        impl_->recorder.reset();
        impl_->release_audio();
        impl_->encoder.reset();
    }
    else if (!impl_->continuous && impl_->elapsed.elapsed() >= 20000)
    {
        stop();
    }
}

void QtRecordingController::shutdown()
{
    impl_->exporter->cancel();
    impl_->delete_target.clear();
    impl_->playback->stop();
    if (!impl_->recorder)
    {
        return;
    }
    poll();
    stop();
    QElapsedTimer deadline;
    deadline.start();
    while (impl_->recorder && deadline.elapsed() < 3000)
    {
        poll();
        stop();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    impl_->recorder.reset(); // Existing recorder cancels/joins on timeout.
    impl_->release_audio();
    impl_->encoder.reset();
    if (active())
    {
        impl_->phase = "Error";
        impl_->detail = "recording shutdown timeout";
    }
}

QJsonObject QtRecordingController::report() const
{
    const auto storage = impl_->catalog ? impl_->catalog->snapshot() : RecordingCatalogSnapshot{};
    const QJsonObject catalog{
        {"phase", QString::fromStdString(storage.phase)},
        {"ready", static_cast<qint64>(storage.ready)},
        {"missing", static_cast<qint64>(storage.missing)},
        {"changed", static_cast<qint64>(storage.changed)},
        {"orphan", static_cast<qint64>(storage.orphan)},
        {"partial", static_cast<qint64>(storage.partial)},
        {"unsafe", static_cast<qint64>(storage.unsafe)},
        {"pending", static_cast<qint64>(storage.pending)},
        {"errors", static_cast<qint64>(storage.errors)},
        {"dropped", static_cast<qint64>(storage.dropped)},
        {"scan_truncated", storage.scan_truncated},
        {"latest_artifact", QString::fromStdString(storage.latest_artifact)},
        {"last_indexed_artifact", QString::fromStdString(storage.last_indexed_artifact)},
        {"error", QString::fromStdString(storage.error)},
        {"recent_limit", static_cast<int>(RecordingCatalog::recent_limit)},
        {"page_number", static_cast<int>(storage.page_number)},
        {"page_after", QString::fromStdString(storage.page_after)},
        {"next_page_after", QString::fromStdString(storage.next_page_after)},
        {"worker_available", storage.worker_available},
        {"delete_phase", QString::fromStdString(storage.delete_phase)},
        {"delete_artifact", QString::fromStdString(storage.delete_artifact)},
        {"delete_reason", QString::fromStdString(storage.delete_reason)},
        {"deleted", qint64(storage.deleted)},
        {"pending_deletions", qint64(storage.pending_deletions)},
        {"recovered_deletions", qint64(storage.recovered_deletions)},
        {"recent", QJsonArray::fromVariantList(catalog_rows(storage))}};
    const auto audio = impl_->audio ? impl_->audio->delivery() : impl_->last_audio_delivery;
    const QJsonObject delivery{
        {"scope", "shared source lifetime; all subscribers"},
        {"submitted_buffers", static_cast<qint64>(audio.submitted_buffers)},
        {"target_not_ready", static_cast<qint64>(audio.target_not_ready)},
        {"before_target_base", static_cast<qint64>(audio.before_target_base)},
        {"invalid_time", static_cast<qint64>(audio.invalid_time)},
        {"queue_overflows", static_cast<qint64>(audio.queue_overflows)},
        {"flow_errors", static_cast<qint64>(audio.flow_errors)},
        {"peak_queue_buffers", static_cast<qint64>(audio.peak_queue_buffers)},
        {"peak_queue_bytes", static_cast<qint64>(audio.peak_queue_bytes)}};
    QJsonArray segments;
    for (const auto& segment : impl_->last.segments)
    {
        segments.push_back(QJsonObject{{"artifact", QString::fromStdString(segment.artifact)},
                                       {"bytes", qint64(segment.bytes)},
                                       {"start_pts", qint64(segment.start_pts)},
                                       {"end_pts", qint64(segment.end_pts)}});
    }
    return {
        {"continuous", impl_->continuous},
        {"segment_seconds", int(impl_->segment_seconds)},
        {"retention_enabled", impl_->retention.enabled},
        {"retention_files", int(impl_->retention.keep_files)},
        {"retention_days", qint64(impl_->retention.max_age_seconds / 86400)},
        {"segments_completed", int(impl_->last.segments_completed)},
        {"retention_removed", int(impl_->last.retention_removed)},
        {"segment_error", QString::fromStdString(impl_->last.segment_error)},
        {"segments", segments},
        {"playback", impl_->playback->report()},
        {"export", impl_->exporter->report()},
        {"catalog", catalog},
        {"storage_policy",
         QJsonObject{
             {"budget_bytes", static_cast<qint64>(impl_->storage_budget)},
             {"file_limit_bytes", static_cast<qint64>(RecordingStoragePolicy{}.file_bytes)},
             {"reserve_bytes", static_cast<qint64>(64u * 1024 * 1024)},
             {"used_before", static_cast<qint64>(impl_->last.storage_used_before)},
             {"available_before", static_cast<qint64>(impl_->last.storage_available_before)},
             {"checked_writes", static_cast<qint64>(impl_->last.storage_checked_writes)},
             {"allowed_end_bytes", static_cast<qint64>(impl_->last.storage_allowed_end_bytes)}}},
        {"shared_audio_delivery", delivery},
        {"shared_listener_audio", impl_->shared_listener_audio},
        {"audio_source",
         impl_->network ? "network_pcm"
         : microphone() ? "MIC"
                        : "silence"},
        {"phase", phase()},
        {"completed", static_cast<int>(impl_->completed)},
        {"artifact", artifact()},
        {"detail", detail()},
        {"failure_reason", failure_reason()},
        {"pcm_input_buffers", static_cast<qint64>(impl_->last.pcm_input_buffers)},
        {"pcm_gap_events", static_cast<qint64>(impl_->last.pcm_gap_events)},
        {"pcm_missing_samples", static_cast<qint64>(impl_->last.pcm_missing_samples)},
        {"pcm_invalid_timestamps", static_cast<qint64>(impl_->last.pcm_invalid_timestamps)},
        {"audio_inserted_samples", static_cast<qint64>(impl_->last.audio_inserted_samples)},
        {"audio_removed_samples", static_cast<qint64>(impl_->last.audio_removed_samples)},
        {"partial_cleanup", QString::fromStdString(impl_->last.partial_cleanup)},
        {"microphone", microphone()},
        {"audio_owner_reused", impl_->audio_owner_reused},
        {"shared_video_encoding", impl_->shared_video_encoding},
        {"encoding_bitrate", static_cast<int>(impl_->encoding_bitrate)},
        {"encoded_video_buffers", static_cast<qint64>(impl_->last.encoded_video_buffers)},
        {"encoded_audio_buffers", static_cast<qint64>(impl_->last.encoded_audio_buffers)},
        {"timestamp_errors", static_cast<qint64>(impl_->last.timestamp_errors)}};
}

QString QtRecordingController::phase() const
{
    return impl_->phase;
}

QString QtRecordingController::detail() const
{
    return impl_->detail;
}

QString QtRecordingController::artifact() const
{
    return impl_->artifact;
}

bool QtRecordingController::active() const
{
    return impl_->phase == "Starting" || impl_->phase == "Recording"
           || impl_->phase == "Finalizing";
}

bool QtRecordingController::microphone() const
{
    return impl_->camera && impl_->microphone;
}

void QtRecordingController::reject(QString detail)
{
    if (!active())
    {
        impl_->phase = "Error";
        impl_->detail = std::move(detail);
        emit changed();
    }
}

void QtRecordingController::set_camera(bool camera)
{
    if (active())
    {
        throw std::logic_error("cannot change an active recording source");
    }
    impl_->camera = camera;
    emit changed();
}

std::shared_ptr<SharedAudioSource> QtRecordingController::shared_audio(bool microphone) const
{
    return active() && impl_->audio && this->microphone() == microphone ? impl_->audio : nullptr;
}

std::shared_ptr<SharedVideoEncoder> QtRecordingController::shared_video_encoder() const
{
    return active() ? impl_->encoder : nullptr;
}

bool QtRecordingController::shared_video_encoding() const
{
    return impl_->shared_video_encoding;
}

unsigned QtRecordingController::encoding_bitrate() const
{
    return impl_->encoding_bitrate;
}

unsigned QtRecordingController::encoding_gop() const
{
    return impl_->encoding_gop;
}
} // namespace rkrobot

namespace rkrobot
{
QString QtRecordingController::failure_reason() const
{
    return impl_->failure_reason;
}
} // namespace rkrobot

namespace rkrobot
{
bool QtRecordingController::task_settled() const
{
    return !impl_->recorder;
}

QJsonObject QtRecordingController::task_configuration() const
{
    return {{"directory", impl_->directory},
            {"microphone", impl_->microphone},
            {"budget_bytes", qint64(impl_->storage_budget)},
            {"continuous", impl_->continuous},
            {"segment_seconds", int(impl_->segment_seconds)},
            {"retention", impl_->retention.enabled},
            {"retention_files", int(impl_->retention.keep_files)},
            {"retention_seconds", qint64(impl_->retention.max_age_seconds)}};
}
} // namespace rkrobot
