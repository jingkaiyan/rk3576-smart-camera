#include "qt_roi_capture.hpp"
#include "qt_snapshot_controller.hpp"

namespace rkrobot
{
QtRoiCapture::QtRoiCapture(QtSnapshotController& snapshot, Source source, QObject* parent)
    : QObject(parent),
      snapshot_(snapshot),
      source_(std::move(source))
{
}

void QtRoiCapture::arm(bool enabled, std::uint64_t entries)
{
    policy_.arm(enabled, entries);
    emit changed();
}

void QtRoiCapture::settle()
{
    if (policy_.snapshot().pending && !snapshot_.active())
    {
        const bool saved = snapshot_.phase() == "Completed";
        policy_.finish(saved);
        emit eventRecorded(saved ? "capture_saved" : "capture_failed",
                           pending_entry_,
                           saved ? "Committed" : "SnapshotFailed",
                           saved ? snapshot_.artifact() : QString{});
        emit changed();
    }
}

void QtRoiCapture::update(const RoiSnapshot& roi, bool ready, bool busy, std::uint64_t now_ms)
{
    settle();
    const auto previous = policy_.snapshot();
    const bool available = ready && roi.enabled && roi.occupied && roi.phase == "Occupied";
    if (policy_.evaluate(roi.entered, available, busy || snapshot_.active(), now_ms))
    {
        pending_entry_ = roi.entered;
        emit eventRecorded("capture_requested", pending_entry_, "Capturing", {});
        snapshot_.start(source_());
        settle(); // Synchronous setup failures must not leave the request pending.
    }
    const auto current = policy_.snapshot();
    if (current.skipped > previous.skipped)
    {
        emit eventRecorded(
            "capture_skipped", roi.entered, QString::fromStdString(current.reason), {});
    }
    if (previous.reason != current.reason || previous.skipped != current.skipped
        || previous.attempted != current.attempted)
    {
        emit changed();
    }
}

bool QtRoiCapture::enabled() const
{
    return policy_.snapshot().enabled;
}

QString QtRoiCapture::detail() const
{
    const auto state = policy_.snapshot();
    if (!state.enabled)
    {
        return QStringLiteral("自动抓拍关闭");
    }
    QString status;
    if (state.reason == "Capturing")
    {
        status = QStringLiteral("正在抓拍");
    }
    else if (state.reason == "Busy")
    {
        status = QStringLiteral("本次进入因任务忙碌跳过");
    }
    else if (state.reason == "Cooldown")
    {
        status = QStringLiteral("本次进入因冷却跳过");
    }
    else if (state.reason == "Limit")
    {
        status = QStringLiteral("已达本次运行上限");
    }
    else if (state.reason == "Unavailable")
    {
        status = QStringLiteral("本次进入因输入失效跳过");
    }
    else if (state.reason == "Failed")
    {
        status = QStringLiteral("抓拍失败，等待下次进入");
    }
    else
    {
        status = QStringLiteral("等待下次进入");
    }
    return QStringLiteral("%1 · 保存 %2 · 尝试 %3/%4")
        .arg(status)
        .arg(state.saved)
        .arg(state.attempted)
        .arg(RoiCapturePolicy::session_limit);
}

QJsonObject QtRoiCapture::report() const
{
    const auto state = policy_.snapshot();
    return {{"enabled", state.enabled},
            {"pending", state.pending},
            {"attempted", static_cast<qint64>(state.attempted)},
            {"saved", static_cast<qint64>(state.saved)},
            {"failed", static_cast<qint64>(state.failed)},
            {"skipped", static_cast<qint64>(state.skipped)},
            {"reason", QString::fromStdString(state.reason)},
            {"cooldown_ms", static_cast<qint64>(RoiCapturePolicy::cooldown_ms)},
            {"session_limit", static_cast<qint64>(RoiCapturePolicy::session_limit)}};
}
} // namespace rkrobot
