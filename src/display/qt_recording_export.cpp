#include "qt_recording_export.hpp"
#include <QElapsedTimer>
#include <algorithm>

namespace rkrobot
{
struct QtRecordingExport::Impl
{
    QString preferred_directory, notice;
    RecordingExporter exporter;
    RecordingExportSnapshot state;
    std::shared_ptr<RecordingOpenRequest> request;
    QElapsedTimer opening;
};

QtRecordingExport::QtRecordingExport(QString default_directory, QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    impl_->preferred_directory = std::move(default_directory);
    timer_.setInterval(50);
    connect(&timer_, &QTimer::timeout, this, &QtRecordingExport::poll);
}

QtRecordingExport::~QtRecordingExport()
{
    timer_.stop();
    if (impl_->request)
    {
        impl_->request->cancel();
    }
    impl_->exporter.cancel(); // Its destructor joins before Impl is destroyed.
}

bool QtRecordingExport::begin(QString artifact,
                              QString directory,
                              std::shared_ptr<RecordingOpenRequest> request)
{
    if (active())
    {
        if (request)
        {
            request->cancel();
        }
        return false;
    }
    impl_->notice.clear();
    impl_->state = {};
    impl_->state.artifact = artifact.toStdString();
    impl_->state.directory = directory.toStdString();
    impl_->preferred_directory = std::move(directory);
    if (!request)
    {
        impl_->state.reason = "source_unavailable";
        impl_->state.phase = "Failed";
        emit changed();
        return false;
    }
    impl_->request = std::move(request);
    impl_->state.phase = "Opening";
    impl_->state.active = true;
    impl_->opening.start();
    timer_.start();
    emit changed();
    return true;
}

void QtRecordingExport::reject(QString detail, QString artifact)
{
    if (active())
    {
        return;
    }
    impl_->state = {};
    impl_->state.artifact = artifact.toStdString();
    impl_->notice = std::move(detail);
    impl_->state.phase = "Failed";
    impl_->state.reason = "rejected";
    emit changed();
}

void QtRecordingExport::cancel()
{
    if (impl_->request)
    {
        impl_->request->cancel();
        impl_->request.reset();
        timer_.stop();
        impl_->state.phase = "Cancelled";
        impl_->state.reason = "cancelled";
        impl_->state.active = false;
    }
    else if (active())
    {
        impl_->exporter.cancel();
        impl_->notice = QStringLiteral("正在取消导出…");
    }
    emit changed();
}

void QtRecordingExport::poll()
{
    if (impl_->request)
    {
        auto result = impl_->request->take();
        if (!result)
        {
            if (impl_->opening.elapsed() > 5000)
            {
                cancel();
                impl_->state.phase = "Failed";
                impl_->state.reason = "source_timeout";
                emit changed();
            }
            return;
        }
        impl_->request.reset();
        if (!result->file
            || !impl_->exporter.start(std::move(result->file), impl_->state.directory))
        {
            impl_->state.active = false;
            impl_->state.phase = "Failed";
            impl_->state.reason = "source_unavailable";
            timer_.stop();
            emit changed();
            return;
        }
    }
    impl_->state = impl_->exporter.snapshot();
    if (!active())
    {
        timer_.stop();
        impl_->notice.clear();
    }
    emit changed();
}

QString QtRecordingExport::phase() const
{
    return QString::fromStdString(impl_->state.phase);
}

QString QtRecordingExport::artifact() const
{
    return QString::fromStdString(impl_->state.artifact);
}

QString QtRecordingExport::directory() const
{
    return impl_->preferred_directory;
}

QString QtRecordingExport::target() const
{
    return QString::fromStdString(impl_->state.target);
}

bool QtRecordingExport::active() const
{
    return impl_->state.active;
}

double QtRecordingExport::progress() const
{
    const auto& state = impl_->state;
    if (state.phase == "Completed")
    {
        return 1.0;
    }
    return state.size ? std::min(0.99, (double(state.copied) + state.verified) / (2.0 * state.size))
                      : 0;
}

QString QtRecordingExport::detail() const
{
    if (!impl_->notice.isEmpty())
    {
        return impl_->notice;
    }
    const auto& state = impl_->state;
    if (state.phase == "Opening")
    {
        return QStringLiteral("正在核对源录像");
    }
    if (state.phase == "Copying")
    {
        return QStringLiteral("正在复制录像，请保持目标存储连接");
    }
    if (state.phase == "Verifying")
    {
        return QStringLiteral("正在校验导出内容");
    }
    if (state.phase == "Publishing")
    {
        return QStringLiteral("正在完成导出");
    }
    if (state.phase == "Completed")
    {
        return QStringLiteral("导出完成，内容校验一致");
    }
    if (state.phase == "Cancelled")
    {
        return QStringLiteral("导出已取消");
    }
    if (state.phase == "Uncertain")
    {
        return QStringLiteral("文件已发布，但持久化未确认，请检查目标存储");
    }
    if (state.partial_retained)
    {
        return QStringLiteral("导出未完成，临时文件清理未确认，请检查目标目录");
    }
    if (state.reason == "target_exists")
    {
        return QStringLiteral("目标同名文件已存在，未覆盖；请选择其他目录");
    }
    if (state.reason == "space_insufficient")
    {
        return QStringLiteral("目标可用空间不足，导出未完成");
    }
    if (state.reason == "source_unavailable" || state.reason == "source_changed")
    {
        return QStringLiteral("源录像缺失、已变化或正在删除，请刷新目录");
    }
    if (state.reason == "source_timeout")
    {
        return QStringLiteral("打开源录像超时，请检查存储");
    }
    if (state.reason == "source_read_failed")
    {
        return QStringLiteral("读取源录像失败，请检查源存储");
    }
    if (state.reason == "hash_mismatch")
    {
        return QStringLiteral("导出内容校验失败，未发布目标文件");
    }
    if (state.reason == "directory_changed")
    {
        return QStringLiteral("目标目录已变化，请重新选择目录");
    }
    if (state.reason == "source_too_large")
    {
        return QStringLiteral("源录像超过4GiB导出上限");
    }
    if (state.reason == "directory_invalid")
    {
        return QStringLiteral("目标目录需填写开发板上的绝对路径");
    }
    if (state.phase == "Failed")
    {
        return QStringLiteral("导出失败，请检查目标目录与存储设备");
    }
    return QStringLiteral("保留原文件名，不覆盖已有文件；默认保留16MiB可用空间");
}

QJsonObject QtRecordingExport::report() const
{
    const auto& state = impl_->state;
    return {{"phase", phase()},
            {"reason", QString::fromStdString(state.reason)},
            {"artifact", artifact()},
            {"directory", QString::fromStdString(state.directory)},
            {"target", target()},
            {"sha256", QString::fromStdString(state.sha256)},
            {"size", qint64(state.size)},
            {"copied", qint64(state.copied)},
            {"verified", qint64(state.verified)},
            {"active", active()},
            {"published", state.published},
            {"staging", QString::fromStdString(state.staging)},
            {"partial_retained", state.partial_retained}};
}
} // namespace rkrobot
