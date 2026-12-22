#include "qt_interaction_controller.hpp"
#include "qt_video_session.hpp"
#include "qt_input_controller.hpp"
#include "qt_recording_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_audio_playback.hpp"

namespace rkrobot
{
struct QtInteractionController::Impl
{
    QString detail;
    QString command, origin, status;
    std::uint64_t accepted{}, rejected{};
};

QtInteractionController::QtInteractionController(QtVideoSession& session, QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>()),
      session_(session)
{
}

QtInteractionController::~QtInteractionController() = default;

bool QtInteractionController::media_busy() const
{
    return session_.recording()->property("active").toBool()
           || session_.publisher()->property("active").toBool()
           || session_.recording_playback_active() || session_.recording_export_active();
}

QString QtInteractionController::finish(QString status, QString detail)
{
    impl_->status = status;
    impl_->detail = std::move(detail);
    if (status == "Accepted" || status == "AlreadyActive")
    {
        ++impl_->accepted;
    }
    else
    {
        ++impl_->rejected;
    }
    emit changed();
    return status;
}

QString QtInteractionController::request(QString command, QString origin, QString request_id)
{
    if (request_id.size() > 48 || (!request_id.isEmpty() && command != "Snapshot")
        || command.size() > 64
        || origin != "ui")
    {
        return finish("UnknownCommand", QStringLiteral("命令格式无效"));
    }
    impl_->command = command;
    impl_->origin = origin;
    auto* input = qobject_cast<QtInputController*>(session_.input());
    auto* recorder = qobject_cast<QtRecordingController*>(session_.recording());
    if (input->busy())
    {
        return finish("Busy", QStringLiteral("输入正在切换，请稍后重试"));
    }
    if (command == "CameraOpen")
    {
        if (session_.source() != "camera")
        {
            if (media_busy() || session_.snapshot()->property("active").toBool())
            {
                return finish("Busy", QStringLiteral("请先结束媒体任务，再打开摄像头"));
            }
            input->apply("camera", {});
            return finish("Accepted", QStringLiteral("已提交摄像头切换，请查看预览状态"));
        }
        command = "PreviewStart";
    }
    if (command == "PreviewStart")
    {
        if (session_.phase() == "Playing" || session_.phase() == "Starting")
        {
            return finish("AlreadyActive", QStringLiteral("预览已启动"));
        }
        session_.start();
    }
    else if (command == "PreviewStop" || command == "CameraClose")
    {
        if (command == "CameraClose"
            && (session_.source() != "camera" || media_busy()
                || session_.snapshot()->property("active").toBool()))
        {
            return finish("Busy", QStringLiteral("当前不是空闲摄像头预览，请先结束录像或推流"));
        }
        session_.stop();
    }
    else if (command == "DetectionStart" || command == "DetectionStop")
    {
        const bool start = command == "DetectionStart";
        if (session_.detecting() == start)
        {
            return finish("AlreadyActive", QStringLiteral("检测已处于目标状态"));
        }
        if (start && session_.phase() != "Playing")
        {
            return finish("Unavailable", QStringLiteral("请先启动预览再检测"));
        }
        session_.toggleDetection();
        if (session_.detecting() != start)
        {
            return finish("Unavailable", session_.detection_detail());
        }
    }
    else if (command == "RecordingStart")
    {
        if (recorder->active())
        {
            return finish("AlreadyActive", QStringLiteral("录像已在运行"));
        }
        const auto receipt = session_.submit_media_task(TaskKind::Recording);
        if (receipt != "Accepted")
        {
            return finish(receipt, QStringLiteral("录像任务未受理，请检查占用和任务存储"));
        }
        if (recorder->phase() == "Error")
        {
            return finish("Unavailable", recorder->detail());
        }
    }
    else if (command == "RecordingStop")
    {
        if (!recorder->active())
        {
            return finish("AlreadyActive", QStringLiteral("当前没有录像任务"));
        }
        if (recorder->phase() != "Recording")
        {
            return finish("Busy", QStringLiteral("录像准备或保存中，请稍后重试"));
        }
        const auto receipt = session_.stop_media_task(TaskKind::Recording);
        if (receipt != "Accepted")
        {
            return finish(receipt, QStringLiteral("录像停止请求未受理"));
        }
    }
    else if (command == "Snapshot")
    {
        if (session_.phase() != "Playing"
            || (request_id.isEmpty() && session_.snapshot()->property("active").toBool()))
        {
            return finish("Busy", QStringLiteral("请等待预览就绪或当前抓拍结束"));
        }
        const auto receipt = session_.submit_media_task(TaskKind::Snapshot, {}, request_id);
        if (receipt != "Accepted")
        {
            return finish(receipt, QStringLiteral("抓拍任务未受理，请检查占用和任务存储"));
        }
    }
    else if (command == "PublishingStop")
    {
        return finish(session_.stop_media_task(TaskKind::Publishing),
                      QStringLiteral("推流停止请求已处理"));
    }
    else
    {
        return finish("UnknownCommand", QStringLiteral("不支持此命令"));
    }
    return finish(session_.phase() == "Error" ? "Unavailable" : "Accepted",
                  session_.phase() == "Error" ? session_.detail()
                                              : QStringLiteral("动作已提交，请查看对应任务状态"));
}

QString
QtInteractionController::requestPublishing(QString endpoint, int bitrate, int gop, bool microphone)
{
    impl_->command = "PublishingStart";
    impl_->origin = "ui";
    auto* input = qobject_cast<QtInputController*>(session_.input());
    auto* publisher = qobject_cast<QtPublishController*>(session_.publisher());
    if (input->busy())
    {
        return finish("Busy", QStringLiteral("输入正在切换，请稍后重试"));
    }
    if (publisher->active())
    {
        return finish("AlreadyActive", QStringLiteral("推流已在运行，请先停止再修改参数"));
    }
    session_.startPublishing(std::move(endpoint), bitrate, gop, microphone);
    return finish(publisher->phase() == "Error" ? "Unavailable" : "Accepted", publisher->detail());
}

QString QtInteractionController::detail() const
{
    return impl_->detail;
}

QJsonObject QtInteractionController::report() const
{
    return {{"status", impl_->status},
            {"command", impl_->command},
            {"origin", impl_->origin},
            {"accepted", static_cast<qint64>(impl_->accepted)},
            {"rejected", static_cast<qint64>(impl_->rejected)}};
}
} // namespace rkrobot
