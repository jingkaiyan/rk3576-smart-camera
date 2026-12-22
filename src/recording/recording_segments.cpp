#include "recording_segments.hpp"
#include <gst/gst.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <mutex>
#include <stdexcept>

namespace rkrobot
{
namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
    {
        throw std::runtime_error(reason);
    }
}
} // namespace

struct RecordingSegments::Impl
{
    int directory, file{-1}, failure_fd{-1};
    Operation operation;
    RecordingStoragePolicy policy;
    Maintenance maintenance;
    std::unique_ptr<RecordingStorageGuard> guard;
    GstElement* sink{nullptr}; // Borrowed while the graph exists.
    mutable std::mutex mutex;
    RecordingSegmentsSnapshot state;
    std::string name, partial;

    struct stat identity
    {
    };

    bool published{false};
    unsigned sequence{0};
    std::uint64_t start_pts{0}, end_pts{0};

    Impl(int fd, Operation op, RecordingStoragePolicy storage, Maintenance callback)
        : directory(fd),
          operation(std::move(op)),
          policy(storage),
          maintenance(std::move(callback))
    {
        require(bool(maintenance), "segment_maintenance_missing");
    }

    void maintain(bool next, const std::string& committed)
    {
        const auto result = maintenance(next, committed);
        state.removed += result.removed.size();
        if (!result.passed)
        {
            throw std::runtime_error(result.reason);
        }
    }

    bool same() const
    {
        struct stat actual
        {
        };

        return ::fstatat(directory, partial.c_str(), &actual, AT_SYMLINK_NOFOLLOW) == 0
               && S_ISREG(actual.st_mode) && actual.st_dev == identity.st_dev
               && actual.st_ino == identity.st_ino;
    }

    void close_file()
    {
        if (file >= 0)
        {
            ::close(file);
            file = -1;
        }
        guard.reset(); // Release the writer lease before catalog deletion.
    }

    void commit()
    {
        if (file < 0)
        {
            return;
        }
        require(guard->snapshot().failure == RecordingStorageFailure::None,
                "segment_storage_failure");

        struct stat actual
        {
        };

        require(same() && ::fstat(file, &actual) == 0 && actual.st_size > 0,
                "segment_identity_changed");
        require(::fsync(file) == 0, "segment_file_sync");
        require(::linkat(directory, partial.c_str(), directory, name.c_str(), 0) == 0,
                "segment_publish");
        published = true; // Never discard data after the publication decision.
        require(::fsync(directory) == 0, "segment_publication_uncertain");
        require(::unlinkat(directory, partial.c_str(), 0) == 0 && ::fsync(directory) == 0,
                "segment_cleanup_uncertain");
        ++state.completed;
        state.recent.push_back({name, std::uint64_t(actual.st_size), start_pts, end_pts});
        if (state.recent.size() > 64)
        {
            state.recent.erase(state.recent.begin());
        }
        close_file();
    }

    void open_next(std::uint64_t pts)
    {
        const auto previous = name;
        commit();
        maintain(true, previous);
        require(sequence < UINT32_MAX - 1, "segment_count_limit");
        guard = std::make_unique<RecordingStorageGuard>(directory, policy);
        guard->begin();
        name = "recording-" + operation.epoch + "-" + std::to_string(operation.task) + "-"
               + std::to_string(++sequence) + ".mp4";
        partial = name + ".partial";

        struct stat existing
        {
        };

        require(::fstatat(directory, name.c_str(), &existing, AT_SYMLINK_NOFOLLOW) != 0
                    && errno == ENOENT,
                "segment_target_exists");
        file = ::openat(
            directory, partial.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        require(file >= 0, "segment_open");
        require(::fstat(file, &identity) == 0, "segment_identity_query");
        published = false;
        start_pts = pts;
        end_pts = pts;
        g_object_set(sink, "fd", file, nullptr);
    }

    static gchar* location(GstElement* splitmux, guint, GstSample* sample, gpointer data)
    {
        auto& self = *static_cast<Impl*>(data);
        std::lock_guard<std::mutex> lock(self.mutex);
        try
        {
            const auto* buffer = gst_sample_get_buffer(sample);
            require(buffer && GST_BUFFER_PTS_IS_VALID(buffer), "segment_missing_pts");
            const auto* segment = gst_sample_get_segment(sample);
            require(segment && segment->format == GST_FORMAT_TIME, "segment_missing_time_axis");
            const auto pts =
                gst_segment_to_running_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
            require(GST_CLOCK_TIME_IS_VALID(pts), "segment_invalid_running_time");
            self.end_pts = pts;
            self.open_next(pts);
        }
        catch (const std::exception& error)
        {
            self.state.error = error.what();
            // Do not leave a prior descriptor configured after failed rotation.
            g_object_set(self.sink, "fd", self.failure_fd, nullptr);
            auto* failure =
                g_error_new_literal(GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_WRITE, error.what());
            gst_element_post_message(splitmux,
                                     gst_message_new_error(GST_OBJECT(splitmux), failure, nullptr));
            g_error_free(failure);
        }
        return g_strdup("fd-managed-segment"); // Not a path used by fdsink.
    }
};

RecordingSegments::RecordingSegments(int directory,
                                     Operation op,
                                     RecordingStoragePolicy policy,
                                     Maintenance maintenance)
    : impl_(std::make_unique<Impl>(directory, std::move(op), policy, std::move(maintenance)))
{
}

RecordingSegments::~RecordingSegments()
{
    finish(false);
    if (impl_->failure_fd >= 0)
    {
        ::close(impl_->failure_fd);
    }
    // Graph must already be NULL; never promote an incomplete current segment.
}

void RecordingSegments::attach(GstElement* splitmux, GstElement* sink)
{
    impl_->failure_fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    require(impl_->failure_fd >= 0, "segment_failure_sink");
    impl_->sink = sink;
    g_signal_connect(splitmux, "format-location-full", G_CALLBACK(Impl::location), impl_.get());
}

RecordingStorageFailure RecordingSegments::check_write(std::uint64_t bytes)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto failure = impl_->state.error.empty() && impl_->guard && impl_->file >= 0
                             ? impl_->guard->check_write(impl_->file, bytes)
                             : RecordingStorageFailure::Io;
    if (failure == RecordingStorageFailure::None)
        failure = impl_->guard->schedule_writeback(impl_->file);
    if (failure != RecordingStorageFailure::None && impl_->state.error.empty())
    {
        impl_->state.error = recording_storage_reason(failure);
    }
    return failure;
}

void RecordingSegments::finish(bool complete, std::uint64_t end_pts)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    try
    {
        if (complete && impl_->file >= 0)
        {
            impl_->end_pts = end_pts;
            const auto name = impl_->name;
            impl_->commit();
            impl_->maintain(false, name);
        }
    }
    catch (const std::exception& error)
    {
        impl_->state.error = error.what();
    }
    if (impl_->file >= 0 && !impl_->published && impl_->same())
    {
        if (::unlinkat(impl_->directory, impl_->partial.c_str(), 0) != 0
            || ::fsync(impl_->directory) != 0)
        {
            impl_->state.error = "segment_cleanup_failed";
        }
    }
    impl_->close_file();
}

RecordingSegmentsSnapshot RecordingSegments::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->state;
}
} // namespace rkrobot
