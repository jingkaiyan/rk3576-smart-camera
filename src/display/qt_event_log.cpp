#include "qt_event_log.hpp"
#include <QDateTime>
#include <QUuid>
#include <QVariantMap>

namespace rkrobot
{
QtEventLog::QtEventLog(QObject* parent)
    : QObject(parent)
{
    state_.phase = "Disabled";
}

void QtEventLog::configure(QString path)
{
    if (journal_)
    {
        return;
    }
    try
    {
        journal_ = std::make_unique<EventJournal>(
            path.toStdString(), QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
        state_ = journal_->snapshot();
    }
    catch (const std::exception&)
    {
        state_.phase = "Error";
        ++state_.errors;
    }
    emit changed();
}

void QtEventLog::append(QString kind, qulonglong entry, QString detail, QString artifact)
{
    if (journal_)
    {
        journal_->append({kind.toStdString(), detail.toStdString(), artifact.toStdString(), entry});
    }
}

void QtEventLog::poll()
{
    if (!journal_)
    {
        return;
    }
    auto next = journal_->snapshot();
    const bool different = next.phase != state_.phase || next.written != state_.written
                           || next.errors != state_.errors || next.dropped != state_.dropped;
    state_ = std::move(next);
    if (different)
    {
        emit changed();
    }
}

void QtEventLog::close()
{
    if (journal_)
    {
        journal_->close();
        poll();
    }
}

QString QtEventLog::detail() const
{
    if (state_.phase == "Disabled")
    {
        return QStringLiteral("事件记录未启用");
    }
    if (state_.phase == "Starting")
    {
        return QStringLiteral("正在打开事件记录…");
    }
    if (state_.errors)
    {
        return QStringLiteral("事件存储异常，视频继续运行");
    }
    return QStringLiteral("保留 %1 条 · 本次丢弃 %2 条").arg(state_.retained).arg(state_.dropped);
}

QVariantList QtEventLog::events() const
{
    QVariantList rows;
    for (const auto& event : state_.recent)
    {
        rows.push_back(QVariantMap{
            {"kind", QString::fromStdString(event.kind)},
            {"time",
             QDateTime::fromMSecsSinceEpoch(event.utc_ms).toLocalTime().toString("MM-dd hh:mm:ss")},
            {"entry", static_cast<qulonglong>(event.entry)},
            {"detail", QString::fromStdString(event.detail)},
            {"artifact", QString::fromStdString(event.artifact)}});
    }
    return rows;
}

QJsonObject QtEventLog::report() const
{
    return {{"phase", QString::fromStdString(state_.phase)},
            {"written", static_cast<qint64>(state_.written)},
            {"retained", static_cast<qint64>(state_.retained)},
            {"queued", static_cast<qint64>(state_.queued)},
            {"dropped", static_cast<qint64>(state_.dropped)},
            {"errors", static_cast<qint64>(state_.errors)},
            {"record_limit", static_cast<int>(EventJournal::record_limit)},
            {"queue_limit", static_cast<int>(EventJournal::queue_limit)}};
}
} // namespace rkrobot
