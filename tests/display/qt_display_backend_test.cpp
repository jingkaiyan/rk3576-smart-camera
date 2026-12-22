#include "qt_input_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_video_session.hpp"
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonArray>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSurfaceFormat>
#include <QTextStream>
#include <gst/gst.h>
#include <filesystem>
#include <stdexcept>

namespace
{
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        throw std::runtime_error(detail);
    }
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 4)
    {
        return 2; // REPORT.json SILENT_PUBLISH_URI SYNTHETIC_NETWORK_URI
    }
    QCoreApplication::setAttribute(Qt::AA_UseOpenGLES);
    QSurfaceFormat format;
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    format.setAlphaBufferSize(8);
    QSurfaceFormat::setDefaultFormat(format);
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    rkrobot::QtVideoSession session("camera");
    session.configure_camera_profile("1080p60");
    session.configure_recording({}, false);
    require(session.rendering_selectable(), "Test requires automatic display policy");
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("videoSession", &session);
    engine.load(QUrl("qrc:/qt_video.qml"));
    require(!engine.rootObjects().isEmpty(), "QML did not load");
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto* surface = window ? window->findChild<QQuickItem*>("videoSurface") : nullptr;
    require(surface, "Stable texture surface missing");
    session.attach(window, surface);
    auto* input = qobject_cast<rkrobot::QtInputController*>(session.input());
    auto* publisher = qobject_cast<rkrobot::QtPublishController*>(session.publisher());
    require(input && publisher, "Media controllers missing");
    enum class Stage
    {
        Native,
        Publishing,
        PublishStopped,
        Texture,
        NativeAgain,
        Synthetic,
        Network,
        CameraRestored,
        FailedNetworkRollback,
        Complete
    };
    Stage stage = Stage::Native;
    QElapsedTimer deadline;
    deadline.start();
    QString failure;
    QJsonObject checkpoints;
    QJsonArray cycles;
    QTimer timer;
    QObject::connect(
        &timer,
        &QTimer::timeout,
        &app,
        [&]
        {
            try
            {
                require(deadline.elapsed() < 100000, "Display/input test timed out");
                require(window->findChild<QQuickItem*>("videoSurface") == surface,
                        "Backend switch destroyed the sink's QML item");
                if (stage == Stage::Publishing)
                {
                    if (publisher->phase() != "Publishing" || publisher->video_buffers() < 30)
                    {
                        return;
                    }
                    require(!session.selectRendering(true) && session.direct_display()
                                && session.phase() == "Playing",
                            "Active publisher did not block renderer replacement");
                    publisher->stop();
                    stage = Stage::PublishStopped;
                    return;
                }
                if (stage == Stage::PublishStopped)
                {
                    if (publisher->active())
                    {
                        return;
                    }
                    require(publisher->phase() == "Stopped" && session.selectRendering(true),
                            "Could not enable image adjustment after publisher drained");
                    stage = Stage::Texture;
                    return;
                }
                if (input->busy() || session.phase() != "Playing" || session.rendered_frames() < 40)
                {
                    return;
                }
                const auto report = session.report();
                const auto native = report.value("drm_preview").toObject();
                if (session.direct_display())
                {
                    const auto atomic = native.value("unified_atomic").toObject();
                    require(native.value("cpu_map_attempts").toInt() == 0
                                && native.value("rejected_buffers").toInt() == 0
                                && atomic.value("errors").toInt() == 0
                                && atomic.value("framebuffer_cache_entries").toInt() <= 8
                                && atomic.value("in_flight").toInt() <= 3,
                            "Native DMA/atomic ownership invariant failed");
                }
                switch (stage)
                {
                case Stage::Native:
                    require(session.direct_display(), "Camera did not choose native scanout");
                    checkpoints.insert("camera_native", report);
                    session.startPublishing(QString::fromLocal8Bit(argv[2]), 6000000, 60, false);
                    stage = Stage::Publishing;
                    break;
                case Stage::Texture:
                    require(!session.direct_display(), "Image adjustment did not choose texture");
                    session.rotate();
                    session.toggleMirror();
                    require(session.rotation() == 90 && session.mirrored(),
                            "Texture rotation/mirror capability regressed");
                    checkpoints.insert("camera_texture", session.report());
                    require(session.selectRendering(false), "Could not restore native preview");
                    stage = Stage::NativeAgain;
                    break;
                case Stage::NativeAgain:
                    require(session.direct_display() && session.rotation() == 0
                                && !session.mirrored(),
                            "Original scanout did not reset unsupported transforms");
                    checkpoints.insert("camera_native_again", report);
                    {
                        unsigned descriptors = 0;
                        for (const auto& entry :
                             std::filesystem::directory_iterator("/proc/self/fd"))
                        {
                            (void)entry;
                            ++descriptors;
                        }
                        cycles.append(QJsonObject{{"fds", int(descriptors)}, {"session", report}});
                    }
                    if (cycles.size() < 3)
                    {
                        require(session.selectRendering(true), "Repeated renderer switch failed");
                        stage = Stage::Texture;
                        break;
                    }
                    input->apply("test", {});
                    stage = Stage::Synthetic;
                    break;
                case Stage::Synthetic:
                    require(session.source() == "test" && !session.direct_display(),
                            "Synthetic source did not choose texture");
                    checkpoints.insert("synthetic_texture", report);
                    input->apply("network", QString::fromLocal8Bit(argv[3]));
                    stage = Stage::Network;
                    break;
                case Stage::Network:
                    require(session.source() == "network" && !session.direct_display()
                                && report.value("network").toObject().value("decoder").toString()
                                       == "mppvideodec",
                            "Network source did not preserve GStreamer/MPP texture decoding");
                    if (session.rendered_frames() < 10)
                    {
                        return;
                    }
                    checkpoints.insert("network_texture", report);
                    input->apply("camera", {});
                    stage = Stage::CameraRestored;
                    break;
                case Stage::CameraRestored:
                    require(session.source() == "camera" && session.direct_display(),
                            "Network-to-camera did not restore native scanout");
                    checkpoints.insert("camera_restored", report);
                    input->apply("network", "srt://127.0.0.1:19991?mode=caller");
                    stage = Stage::FailedNetworkRollback;
                    break;
                case Stage::FailedNetworkRollback:
                    require(session.source() == "camera" && session.direct_display()
                                && input->detail().contains(QString::fromUtf8("已恢复")),
                            "Failed input did not roll back to native camera preview");
                    checkpoints.insert("failed_input_restored", report);
                    stage = Stage::Complete;
                    app.quit();
                    break;
                default:
                    break;
                }
            }
            catch (const std::exception& error)
            {
                failure = QString::fromUtf8(error.what());
                app.quit();
            }
        });
    timer.start(100);
    QTimer::singleShot(750, &session, &rkrobot::QtVideoSession::start);
    app.exec();
    session.shutdown();
    const auto final = session.report();
    const auto atomic = final.value("drm_preview").toObject().value("unified_atomic").toObject();
    const bool released = final.value("shared_video_subscribers").toInt(-1) == 0
                          && final.value("camera_format_restored").toBool()
                          && atomic.value("framebuffer_cache_entries").toInt(-1) == 0
                          && atomic.value("in_flight").toInt(-1) == 0;
    const bool passed = stage == Stage::Complete && failure.isEmpty() && released;
    const QJsonObject report{{"passed", passed},
                             {"failure", failure},
                             {"elapsed_ms", deadline.elapsed()},
                             {"released", released},
                             {"render_cycles", cycles},
                             {"checkpoints", checkpoints},
                             {"final", final},
                             {"scope",
                              "Display/input transitions and one injected failed input; "
                              "silent SRT, no MIC or AI"}};
    QSaveFile file(QString::fromLocal8Bit(argv[1]));
    const auto bytes = QJsonDocument(report).toJson();
    const bool saved =
        file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
    QTextStream(stdout) << "Display backend transitions: " << (passed ? "passed" : "failed") << ' '
                        << failure << '\n';
    return passed && saved ? 0 : 1;
}
