#include "gst_thread_policy.hpp"
#include "thread_policy.hpp"
#include "qt_snapshot_controller.hpp"
#include "snapshot_encoder.hpp"
#include "shared_video_source.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QSaveFile>
#include <QUuid>
#include <gst/app/gstappsink.h>
#include <sys/stat.h>
#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rkrobot
{
namespace
{
struct EncodedSample
{
    GstSample* sample{};
    GstMapInfo map{};
    bool mapped{};

    ~EncodedSample()
    {
        if (mapped)
        {
            gst_buffer_unmap(gst_sample_get_buffer(sample), &map);
        }
        if (sample)
        {
            gst_sample_unref(sample);
        }
    }
};
} // namespace

struct QtSnapshotController::Impl
{
    QString directory;
    QString phase{"Idle"};
    QString artifact;
    QString detail;
    unsigned completed{};
    bool active{};
    GstElement* pipeline{};
    GstElement* sink{};
    std::shared_ptr<SharedVideoSource> source;
    std::thread worker;
    std::atomic<bool> stopping{false};
    std::mutex mutex;
    bool done{};
    QString worker_error;
    QString saved_path;
    int saved_width{};
    int saved_height{};
    qint64 saved_bytes{};
    bool last_hardware{};

    void release()
    {
        stopping = true;
        if (worker.joinable())
        {
            worker.join();
        }
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
        }
        if (sink)
        {
            gst_object_unref(sink);
            sink = nullptr;
        }
        if (pipeline)
        {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
        source.reset();
        active = false;
    }

    void capture(QString path) noexcept
    {
        QString failure;
        QString saved;
        int width = 0;
        int height = 0;
        qint64 bytes = 0;
        bool hardware=false;
        try
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            EncodedSample frame;
            while (!stopping && std::chrono::steady_clock::now() < deadline)
            {
                frame.sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
                if (frame.sample)
                {
                    break;
                }
                auto* bus = gst_element_get_bus(pipeline);
                auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                gst_object_unref(bus);
                if (message)
                {
                    GError* error = nullptr;
                    gst_message_parse_error(message, &error, nullptr);
                    const std::string text = error ? error->message : "JPEG pipeline error";
                    g_clear_error(&error);
                    gst_message_unref(message);
                    throw std::runtime_error(text);
                }
            }
            if (stopping)
            {
                throw std::runtime_error("Snapshot cancelled");
            }
            if (!frame.sample)
            {
                throw std::runtime_error("Snapshot input timed out");
            }
            // release() joins the worker before touching these references.
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(sink);
            sink = nullptr;
            gst_object_unref(pipeline);
            pipeline = nullptr;
            auto* raw = frame.sample;
            frame.sample = nullptr;
            frame.sample = encode_snapshot(raw, hardware);
            if (!frame.sample)
            {
                throw std::runtime_error("JPEG encoding failed");
            }
            auto* buffer = gst_sample_get_buffer(frame.sample);
            frame.mapped = buffer && gst_buffer_map(buffer, &frame.map, GST_MAP_READ);
            if (!frame.mapped || frame.map.size < 4 || frame.map.size > 16 * 1024 * 1024
                || frame.map.data[0] != 0xff || frame.map.data[1] != 0xd8)
            {
                throw std::runtime_error("Invalid or oversized JPEG output");
            }
            QSaveFile file(path);
            if (!file.open(QIODevice::WriteOnly)
                || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
                || file.write(reinterpret_cast<const char*>(frame.map.data), frame.map.size)
                       != static_cast<qint64>(frame.map.size)
                || stopping || !file.commit())
            {
                throw std::runtime_error("Snapshot save failed or cancelled");
            }
            auto* caps = gst_sample_get_caps(frame.sample);
            if (caps && gst_caps_get_size(caps))
            {
                const auto* format = gst_caps_get_structure(caps, 0);
                gst_structure_get_int(format, "width", &width);
                gst_structure_get_int(format, "height", &height);
            }
            bytes = static_cast<qint64>(frame.map.size);
            saved = std::move(path);
        }
        catch (const std::exception& error)
        {
            failure = QString::fromUtf8(error.what());
        }
        std::lock_guard<std::mutex> lock(mutex);
        worker_error = std::move(failure);
        saved_path = std::move(saved);
        saved_width = width;
        saved_height = height;
        saved_bytes = bytes;
        last_hardware = hardware;
        done = true;
    }
};

QtSnapshotController::QtSnapshotController(QObject* parent)
    : QObject(parent),
      impl_(std::make_unique<Impl>())
{
    impl_->directory = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../qt-snapshots");
}

QtSnapshotController::~QtSnapshotController()
{
    shutdown();
}

void QtSnapshotController::configure(QString directory)
{
    if (!active() && !directory.isEmpty())
    {
        impl_->directory = QDir::cleanPath(std::move(directory));
    }
}

void QtSnapshotController::start(std::shared_ptr<SharedVideoSource> source)
{
    if (active())
    {
        return; // One pending request; never create an unbounded work queue.
    }
    impl_->artifact.clear();
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->saved_width = 0;
        impl_->saved_height = 0;
        impl_->saved_bytes = 0;
    }
    impl_->detail.clear();
    try
    {
        if (!source)
        {
            throw std::runtime_error("Start preview before taking a snapshot");
        }
        if (!QDir::isAbsolutePath(impl_->directory) || !QDir().mkpath(impl_->directory)
            || ::chmod(impl_->directory.toLocal8Bit().constData(), 0700) != 0)
        {
            throw std::runtime_error("Private snapshot directory unavailable");
        }
        impl_->source = std::move(source);
        GError* error = nullptr;
        const std::string graph = "appsrc name=camera ! appsink name=snapshot sync=false "
                                  "max-buffers=1 drop=true enable-last-sample=false";
        impl_->pipeline = gst_parse_launch(graph.c_str(), &error);
        if (error || !impl_->pipeline)
        {
            const std::string message = error ? error->message : "Cannot allocate JPEG pipeline";
            g_clear_error(&error);
            throw std::runtime_error(message);
        }
        impl_->sink = gst_bin_get_by_name(GST_BIN(impl_->pipeline), "snapshot");
        if (!impl_->sink)
        {
            throw std::runtime_error("JPEG output sink unavailable");
        }
        impl_->source->attach(impl_->pipeline, SharedDeliveryPolicy::SinglePendingVideo);
        threads::bind_tasks(impl_->pipeline, threads::Role::Snapshot);
        if (gst_element_set_state(impl_->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("JPEG pipeline could not start");
        }
        impl_->stopping = false;
        impl_->done = false;
        impl_->worker_error.clear();
        impl_->saved_path.clear();
        const auto path =
            QDir(impl_->directory).filePath(QUuid::createUuid().toString(QUuid::Id128) + ".jpg");
        impl_->active = true;
        impl_->worker = std::thread(
            [this, path]
            {
                threads::apply(threads::Role::Snapshot);
                impl_->capture(path);
            });
        impl_->phase = "Capturing";
    }
    catch (const std::exception& error)
    {
        impl_->release();
        impl_->phase = "Error";
        impl_->detail = QString::fromUtf8(error.what());
    }
    emit changed();
}

void QtSnapshotController::poll()
{
    if (!active())
    {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->done)
        {
            return;
        }
        impl_->detail = impl_->worker_error;
        impl_->artifact = impl_->saved_path;
    }
    impl_->release();
    impl_->phase = impl_->detail.isEmpty() ? "Completed" : "Error";
    if (impl_->phase == "Completed")
    {
        ++impl_->completed;
    }
    emit changed();
}

void QtSnapshotController::shutdown()
{
    if (active())
    {
        impl_->release();
        // A file may have committed just before shutdown. Report that success
        // after joining instead of hiding a saved image behind Cancelled.
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->artifact = impl_->saved_path;
            impl_->detail = impl_->worker_error;
        }
        if (!impl_->artifact.isEmpty())
        {
            impl_->phase = "Completed";
            ++impl_->completed;
        }
        else
        {
            impl_->phase = "Cancelled";
        }
        emit changed();
    }
}

bool QtSnapshotController::active() const
{
    return impl_->active;
}

QString QtSnapshotController::phase() const
{
    return impl_->phase;
}

QString QtSnapshotController::artifact() const
{
    return impl_->artifact;
}

QString QtSnapshotController::detail() const
{
    return impl_->detail;
}

QJsonObject QtSnapshotController::report() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return {{"phase", phase()},
            {"artifact", artifact()},
            {"detail", detail()},
            {"completed", static_cast<int>(impl_->completed)},
            {"encoder", impl_->last_hardware ? "mppjpegenc (RGA DMA)" : "jpegenc (CPU)"},
            {"jpeg_quality", 90},
            {"width", impl_->saved_width},
            {"height", impl_->saved_height},
            {"jpeg_bytes", impl_->saved_bytes},
            {"content", "source frame; excludes Qt shader and overlay"}};
}
} // namespace rkrobot

namespace rkrobot
{
QString QtSnapshotController::task_directory() const
{
    return impl_->directory;
}
} // namespace rkrobot
