#include "qt_input_controller.hpp"
#include "qt_video_session.hpp"
#include <QTimer>
#include <exception>

namespace rkrobot
{
QtInputController::QtInputController(QtVideoSession& session, QObject* parent)
    : QObject(parent),
      session_(session)
{
    connect(&session_, &QtVideoSession::changed, this, &QtInputController::observe);
}

bool QtInputController::busy() const
{
    return stage_ != Stage::Idle;
}

QString QtInputController::detail() const
{
    return detail_;
}

QString QtInputController::endpoint() const
{
    return session_.network_endpoint();
}

void QtInputController::apply(QString source, QString endpoint)
{
    if (busy())
    {
        return;
    }
    previous_source_ = session_.source();
    previous_endpoint_ = session_.network_endpoint();
    previous_running_ = session_.phase() == "Playing" || session_.phase() == "Starting";
    previous_detection_ = session_.detecting();
    failure_.clear();
    restore_queued_ = false;
    stage_ = Stage::Applying;
    detail_ = QStringLiteral("正在应用输入配置…");
    emit changed();
    try
    {
        session_.configure_source(std::move(source), std::move(endpoint));
        session_.start();
    }
    catch (const std::exception& error)
    {
        finish(QStringLiteral("配置未生效：%1").arg(QString::fromUtf8(error.what())));
    }
}

void QtInputController::observe()
{
    if (!busy() || restore_queued_)
    {
        return;
    }
    if (session_.phase() == "Error")
    {
        if (stage_ == Stage::Restoring)
        {
            finish(QStringLiteral("新输入启动失败，恢复原输入也失败：%1").arg(session_.detail()));
            return;
        }
        failure_ = session_.detail();
        stage_ = Stage::Restoring;
        restore_queued_ = true;
        detail_ = QStringLiteral("输入启动失败，正在恢复原配置…");
        emit changed();
        // Leave the current GStreamer error callback before releasing objects.
        QTimer::singleShot(0, this, &QtInputController::restore);
        return;
    }
    if (session_.phase() != "Playing" || session_.received_frames() == 0)
    {
        return;
    }
    const bool restored = stage_ == Stage::Restoring;
    finish(restored ? QStringLiteral("输入启动失败，已恢复原配置：%1").arg(failure_)
                    : QStringLiteral("输入已生效，正在接收画面"));
    if (previous_detection_ && !session_.detecting())
    {
        session_.toggleDetection();
    }
}

void QtInputController::restore()
{
    restore_queued_ = false;
    try
    {
        session_.configure_source(previous_source_, previous_endpoint_);
        if (previous_running_)
        {
            session_.start();
        }
        else
        {
            finish(QStringLiteral("输入启动失败，已恢复原配置并保持待机：%1").arg(failure_));
        }
    }
    catch (const std::exception& error)
    {
        finish(QStringLiteral("恢复原配置失败：%1").arg(QString::fromUtf8(error.what())));
    }
}

void QtInputController::finish(QString detail)
{
    stage_ = Stage::Idle;
    detail_ = std::move(detail);
    emit changed();
}
} // namespace rkrobot
