#include "qt_atomic_display.hpp"
#include "qt_remote_input.hpp"
#include "qt_drm_remote.hpp"
#include "drm_writeback.hpp"
#include <QGuiApplication>
#include <QQuickWindow>
#include <QTimer>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <chrono>
#if RKROBOT_UI_K7
#include "third_party/qt-qpa-5.15.13/qplatformnativeinterface.h"
#endif

namespace rkrobot
{
namespace
{
struct IdleState
{
    std::mutex mutex;
    std::condition_variable ready;
    bool idle{false};
};

class IdleVideoPad final
{
  public:
    explicit IdleVideoPad(GstPad* pad)
        : pad_(pad),
          state_(std::make_shared<IdleState>())
    {
        if (!pad_)
        {
            return;
        }
        id_ = gst_pad_add_probe(
            pad_,
            GST_PAD_PROBE_TYPE_IDLE,
            [](GstPad*, GstPadProbeInfo*, gpointer data)
            {
                const auto state = *static_cast<std::shared_ptr<IdleState>*>(data);
                std::lock_guard<std::mutex> lock(state->mutex);
                state->idle = true;
                state->ready.notify_all();
                return GST_PAD_PROBE_OK;
            },
            new std::shared_ptr<IdleState>(state_),
            [](gpointer p)
            {
                delete static_cast<std::shared_ptr<IdleState>*>(p);
            });
    }

    bool wait()
    {
        if (!pad_)
        {
            return true;
        }
        std::unique_lock<std::mutex> lock(state_->mutex);
        return state_->ready.wait_for(lock,
                                      std::chrono::milliseconds(250),
                                      [&]
                                      {
                                          return state_->idle;
                                      });
    }

    ~IdleVideoPad()
    {
        if (pad_ && id_)
        {
            gst_pad_remove_probe(pad_, id_);
        }
    }

  private:
    GstPad* pad_{};
    gulong id_{};
    std::shared_ptr<IdleState> state_;
};

struct RemoteState
{
    QString directory{qEnvironmentVariable("RKROBOT_DRM_REMOTE_DIR")};
    std::mutex mutex;
    std::atomic<bool> enabled{false}, stopped{false};
    std::atomic<quint64> skipped{0}, errors{0}, frames{0};
    std::atomic<quint64> capture_total_us{0}, capture_max_us{0}, pause_total_us{0},
        publish_total_us{0};
    std::unique_ptr<DrmWriteback> writeback;
    GstPad* video_pad{};
    gint64 last_capture{};

    ~RemoteState()
    {
        if (video_pad)
        {
            gst_object_unref(video_pad);
        }
    }

    void capture(QQuickWindow* window)
    {
        if (!enabled.load())
        {
            return;
        }
        const auto now = g_get_monotonic_time();
        std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
        if (!lock || !enabled.load() || now - last_capture < 333333)
        {
            return;
        }
        if (unified_atomic_display() && video_pad)
        {
            return; // Active video uses its shared-context GPU mirror.
        }
        // The render thread cannot submit its next Qt flip until this slot
        // returns. Block the video pad at IDLE, after the last sink commit.
        // Thus neither producer commits while the writeback fence is pending.
        try
        {
#if RKROBOT_UI_K7
            if (!writeback)
            {
                auto* native = QGuiApplication::platformNativeInterface();
                const int fd =
                    int(reinterpret_cast<qintptr>(native->nativeResourceForIntegration("dri_fd")));
                const auto crtc = unsigned(reinterpret_cast<quintptr>(
                    native->nativeResourceForScreen("dri_crtcid", window->screen())));
                writeback = std::make_unique<DrmWriteback>(fd, crtc, directory);
            }
            const auto pause_start = g_get_monotonic_time();
            {
                IdleVideoPad pause(video_pad);
                if (!pause.wait())
                {
                    ++skipped;
                    return;
                }
                const auto capture_start = g_get_monotonic_time();
                writeback->capture();
                const auto capture_us =
                    static_cast<quint64>(g_get_monotonic_time() - capture_start);
                capture_total_us += capture_us;
                auto maximum = capture_max_us.load();
                while (maximum < capture_us
                       && !capture_max_us.compare_exchange_weak(maximum, capture_us))
                {
                }
            }
            pause_total_us += static_cast<quint64>(g_get_monotonic_time() - pause_start);
            // The out-fence is complete: resume local video BEFORE CPU/file
            // publishing for VNC. Remote pixel handling is a separate branch.
            const auto publish_start = g_get_monotonic_time();
            writeback->publish();
            publish_total_us += static_cast<quint64>(g_get_monotonic_time() - publish_start);
            ++frames;
            last_capture = now;
#else
            (void)window;
#endif
        }
        catch (const std::exception& e)
        {
            ++errors;
            enabled = false;
            qWarning("DRM remote capture disabled: %s", e.what());
        }
    }
};
} // namespace

struct QtDrmRemote::Impl
{
    std::shared_ptr<RemoteState> state{std::make_shared<RemoteState>()};
    QTimer timer;
    std::unique_ptr<QtRemoteInput> input;
    QMetaObject::Connection connection;
};

QtDrmRemote::QtDrmRemote()
    : impl_(std::make_unique<Impl>())
{
}

QtDrmRemote::~QtDrmRemote()
{
    shutdown();
}

void QtDrmRemote::attach(QQuickWindow* window)
{
    auto s = impl_->state;
    if (s->directory.isEmpty())
    {
        return;
    }
    impl_->input = std::make_unique<QtRemoteInput>(window);
    s->enabled = true;
    impl_->connection = QObject::connect(
        window,
        &QQuickWindow::frameSwapped,
        window,
        [s, window]
        {
            s->capture(window);
        },
        Qt::DirectConnection);
    QObject::connect(&impl_->timer, &QTimer::timeout, window, &QQuickWindow::update);
    impl_->timer.start(333);
}

void QtDrmRemote::suspend()
{
    auto& s = *impl_->state;
    s.enabled = false;
    std::lock_guard<std::mutex> lock(s.mutex);
}

void QtDrmRemote::set_video_sink(GstElement* sink)
{
    auto& s = *impl_->state;
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.video_pad)
    {
        gst_object_unref(s.video_pad);
    }
    s.video_pad = sink ? gst_element_get_static_pad(sink, "sink") : nullptr;
    s.enabled = !s.directory.isEmpty() && !s.stopped.load() && s.errors.load() == 0;
}

void QtDrmRemote::shutdown()
{
    if (!impl_)
    {
        return;
    }
    auto& s = *impl_->state;
    s.stopped = true;
    suspend();
    impl_->input.reset();
    impl_->timer.stop();
    QObject::disconnect(impl_->connection);
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.video_pad)
    {
        gst_object_unref(s.video_pad);
        s.video_pad = nullptr;
    }
    s.writeback.reset();
}

QJsonObject QtDrmRemote::report() const
{
    const auto& s = *impl_->state;
    return {
        {"requested", !s.directory.isEmpty()},
        {"enabled", s.enabled.load()},
        {"frames", qint64(s.frames.load())},
        {"errors", qint64(s.errors.load())},
        {"busy_skips", qint64(s.skipped.load())},
        {"capture_limit_fps", 3},
        {"capture_includes_fence_wait", true},
        {"capture_mean_ms", s.frames ? s.capture_total_us.load() / 1000.0 / s.frames.load() : 0},
        {"capture_max_ms", s.capture_max_us.load() / 1000.0},
        {"video_pause_mean_ms", s.frames ? s.pause_total_us.load() / 1000.0 / s.frames.load() : 0},
        {"remote_publish_mean_ms",
         s.frames ? s.publish_total_us.load() / 1000.0 / s.frames.load() : 0},
        {"scope", "final display writeback; remote CPU publishing only"}};
}
} // namespace rkrobot
