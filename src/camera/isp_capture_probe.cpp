#include "isp_frame_binding.hpp"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void interrupt(int)
{
    interrupted = 1;
}

void query(int fd, unsigned long request, void* value)
{
    int status;
    do
    {
        status = ::ioctl(fd, request, value);
    } while (status < 0 && errno == EINTR);
    if (status < 0)
    {
        throw std::runtime_error("ISP format ioctl failed");
    }
}

std::string layout_text(const v4l2_format& format)
{
    std::ostringstream text;
    rkrobot::write_nv12_file_layout(text, rkrobot::nv12_file_layout(format));
    return text.str();
}

class DeviceLease
{
  public:
    explicit DeviceLease(const char* path)
        : fd_(::open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC))
    {
        if (fd_ < 0)
        {
            throw std::runtime_error("Cannot open ISP device");
        }
        try
        {
            if (::flock(fd_, LOCK_EX | LOCK_NB))
            {
                throw std::runtime_error("Camera is leased");
            }
            original_.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
            query(fd_, VIDIOC_G_FMT, &original_);
            before_ = layout_text(original_);
            armed_ = true;
        }
        catch (...)
        {
            ::close(fd_);
            throw;
        }
    }

    ~DeviceLease()
    {
        try
        {
            restore();
        }
        catch (...)
        {
            std::cerr << "ISP format restoration failed; inspect device before reuse\n";
        }
        ::close(fd_);
    }

    DeviceLease(const DeviceLease&) = delete;
    DeviceLease& operator=(const DeviceLease&) = delete;

    const std::string& before() const
    {
        return before_;
    }

    void restore()
    {
        if (!armed_)
        {
            return;
        }
        v4l2_format actual{};
        actual.type = original_.type;
        query(fd_, VIDIOC_G_FMT, &actual);
        if (layout_text(actual) == before_)
        {
            armed_ = false;
            return;
        }
        auto wanted = original_;
        query(fd_, VIDIOC_S_FMT, &wanted);
        query(fd_, VIDIOC_G_FMT, &actual);
        if (layout_text(actual) != before_)
        {
            throw std::runtime_error("Restored ISP format differs");
        }
        armed_ = false;
    }

  private:
    int fd_;
    v4l2_format original_{};
    std::string before_;
    bool armed_{};
};

void text_file(const std::filesystem::path& path, const std::string& text)
{
    const auto temporary = path.string() + ".part";
    std::ofstream file(temporary);
    file << text;
    file.close();
    if (!file)
    {
        throw std::runtime_error("Cannot save diagnostic metadata");
    }
    std::filesystem::rename(temporary, path);
}

void save_frame(const std::filesystem::path& output,
                unsigned index,
                const rkvision::Frame& frame,
                const rkrobot::BoundIspFrame& bound,
                std::ostream& manifest)
{
    const auto stem = "frame-" + std::to_string(index);
    std::ofstream raw(output / (stem + ".nv12"), std::ios::binary);
    for (const auto& plane : frame.planes())
    {
        raw.write(reinterpret_cast<const char*>(plane.data), plane.bytes);
    }
    raw.close();
    if (!raw)
    {
        throw std::runtime_error("Incomplete ISP frame write");
    }
    std::ostringstream layout;
    rkrobot::write_nv12_file_layout(layout, bound.layout);
    text_file(output / (stem + ".layout"), layout.str());
    const auto stats =
        rkrobot::measure_nv12(bound.image, {0, 0, bound.image.width, bound.image.height});
    const auto& info = frame.info();
    manifest << (index ? "," : "") << "{\"index\":" << index << ",\"sequence\":" << info.sequence
             << ",\"timestamp_us\":" << info.timestamp_us << ",\"flags\":" << info.flags
             << ",\"payload_bytes\":" << bound.layout.file_bytes << ",\"y_mean\":" << stats.y_mean
             << ",\"y_stddev\":" << stats.y_stddev
             << ",\"luma_gradient_energy\":" << stats.luma_gradient_energy << ",\"planes\":[";
    for (std::size_t i = 0; i < frame.planes().size(); ++i)
    {
        const auto& plane = frame.planes()[i];
        manifest << (i ? "," : "") << "{\"bytes\":" << plane.bytes
                 << ",\"data_offset\":" << plane.data_offset << ",\"stride\":" << plane.stride
                 << ",\"mapped_size\":" << plane.mapped_size << '}';
    }
    manifest << "]}";
}

void capture(const std::filesystem::path& output, const std::string& device, std::ostream& frames)
{
    rkvision::CaptureConfig config;
    config.device = device;
    config.width = 3840;
    config.height = 2160;
    config.api = rkvision::BufferApi::MultiPlanar;
    auto camera = rkvision::CameraSession::start(config);
    if (camera->device().current.width != 3840 || camera->device().current.height != 2160)
    {
        throw std::runtime_error("Requested 4K mode was not negotiated");
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    unsigned received = 0, saved = 0;
    while (saved < 3)
    {
        if (interrupted || std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error("ISP capture cancelled or deadline exceeded");
        }
        try
        {
            auto frame = camera->next(100);
            const auto bound = rkrobot::bind_isp_frame(
                camera->device().current, frame.planes(), frame.info().flags);
            if (received >= 120 && (received - 120) % 30 == 0)
            {
                save_frame(output, saved++, frame, bound, frames);
            }
            ++received;
        }
        catch (const rkvision::CaptureTimeout&)
        {
        }
    }
    camera->stop();
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 2 && std::string(argv[1]) == "--help")
        {
            std::cout << "isp_capture_probe --device /dev/videoN --output NEW_DIRECTORY\n"
                         "Temporarily request 3840x2160 NV12/NV12M; restore original format.\n"
                         "Skip 120 valid buffers; save 3 frames spaced by 30 dequeues.\n"
                         "No IQ/3A writes or audio. Incomplete runs have no manifest.json.\n";
            return 0;
        }
        if (argc != 5 || std::string(argv[1]) != "--device" || std::string(argv[3]) != "--output")
        {
            throw std::invalid_argument("Expected --device PATH --output NEW_DIRECTORY");
        }
        const std::filesystem::path output(argv[4]);
        if (!std::filesystem::create_directory(output))
        {
            throw std::runtime_error("Output directory must not already exist");
        }
        std::filesystem::permissions(output, std::filesystem::perms::owner_all);
        std::signal(SIGINT, interrupt);
        std::signal(SIGTERM, interrupt);
        DeviceLease lease(argv[2]);
        text_file(output / "format-before.layout", lease.before());
        std::ostringstream frames;
        frames << std::setprecision(10);
        capture(output, argv[2], frames);
        lease.restore();
        text_file(output / "format-after.layout", lease.before());
        text_file(output / "manifest.json",
                  "{\"complete\":true,\"frame_payload_binding_verified\":true,"
                  "\"three_a_frame_binding_verified\":false,\"format_restored\":true,"
                  "\"new_capture\":true,\"audio\":false,\"frames\":["
                      + frames.str() + "]}\n");
        std::cout << "Captured 3 frame-bound 4K NV12 samples; original format restored\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "isp_capture_probe: " << error.what() << '\n';
        return 1;
    }
}
