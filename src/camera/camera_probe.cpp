#include "camera_capture.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <linux/videodev2.h>
#include <sstream>
#include <sys/file.h>
#include <unistd.h>

namespace
{
volatile std::sig_atomic_t interrupted = 0;

void signal_handler(int)
{
    interrupted = 1;
}

std::string json(const std::string& s)
{
    std::ostringstream out;
    out << '"';
    for (unsigned char c : s)
    {
        if (c == '"' || c == '\\')
        {
            out << '\\' << c;
        }
        else if (c < 32)
        {
            out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c)
                << std::dec;
        }
        else
        {
            out << c;
        }
    }
    return out.str() + '"';
}

unsigned number(const std::string& s, unsigned limit)
{
    std::size_t end = 0;
    if (s.empty() || s[0] == '-')
    {
        throw rkvision::CameraError("invalid nonnegative integer");
    }
    auto n = std::stoul(s, &end);
    if (end != s.size() || n > limit)
    {
        throw rkvision::CameraError("numeric argument out of range");
    }
    return static_cast<unsigned>(n);
}

void info(const rkvision::DeviceInfo& d)
{
    std::cout << "{\"event\":\"device\",\"device\":" << json(d.path)
              << ",\"driver\":" << json(d.driver) << ",\"card\":" << json(d.card)
              << ",\"bus\":" << json(d.bus) << ",\"api\":"
              << json(d.api == rkvision::BufferApi::MultiPlanar ? "mplane" : "single")
              << ",\"width\":" << d.current.width << ",\"height\":" << d.current.height
              << ",\"fourcc\":" << json(rkvision::fourcc_string(d.current.fourcc))
              << ",\"strides\":[";
    for (unsigned i = 0; i < d.current.strides.size(); ++i)
    {
        std::cout << (i ? "," : "") << d.current.strides[i];
    }
    std::cout << "],\"image_sizes\":[";
    for (unsigned i = 0; i < d.current.image_sizes.size(); ++i)
    {
        std::cout << (i ? "," : "") << d.current.image_sizes[i];
    }
    std::cout << "]}" << std::endl;
}

struct Lock
{
    int fd = -1;

    Lock()
    {
        const auto path = "/tmp/rkvision-camera-" + std::to_string(getuid()) + ".lock";
        fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0)
        {
            throw rkvision::CameraError("cannot open camera ownership lock");
        }
        if (::flock(fd, LOCK_EX | LOCK_NB) < 0)
        {
            ::close(fd);
            fd = -1;
            throw rkvision::CameraError("another camera tool/service owns capture");
        }
    }

    ~Lock()
    {
        if (fd >= 0)
        {
            ::close(fd);
        }
    }
};
} // namespace

int main(int argc, char** argv)
{
    try
    {
        rkvision::CaptureConfig config;
        unsigned frames = 300, cycles = 1, timeout = 2000;
        bool inspect = false, trace = false;
        for (int i = 1; i < argc; ++i)
        {
            const std::string key = argv[i];
            if (key == "--help")
            {
                std::cout << "camera_probe --device /dev/videoN [--inspect] [--width N --height N "
                             "--format NV12]\n"
                             "  [--frames N --cycles N --buffers 2..8 --timeout-ms N "
                             "--export-dmabuf --trace]\n"
                             "Emits JSONL. Use an ISP capture node discovered with media-ctl, not "
                             "a fixed video number.\n";
                return 0;
            }
            if (key == "--inspect")
            {
                inspect = true;
                continue;
            }
            if (key == "--trace")
            {
                trace = true;
                continue;
            }
            if (key == "--export-dmabuf")
            {
                config.export_dmabuf = true;
                continue;
            }
            if (++i >= argc)
            {
                throw rkvision::CameraError("missing argument for " + key);
            }
            const std::string value = argv[i];
            if (key == "--device")
            {
                config.device = value;
            }
            else if (key == "--width")
            {
                config.width = number(value, 16384);
            }
            else if (key == "--height")
            {
                config.height = number(value, 16384);
            }
            else if (key == "--format")
            {
                config.fourcc = rkvision::parse_fourcc(value);
            }
            else if (key == "--frames")
            {
                frames = number(value, 1000000000);
            }
            else if (key == "--cycles")
            {
                cycles = number(value, 10000);
            }
            else if (key == "--buffers")
            {
                config.buffers = number(value, rkvision::kMaxCaptureBuffers);
            }
            else if (key == "--timeout-ms")
            {
                timeout = number(value, 60000);
            }
            else
            {
                throw rkvision::CameraError("unknown option: " + key);
            }
        }
        if (config.device.empty())
        {
            throw rkvision::CameraError("--device is required");
        }
        if (inspect)
        {
            info(rkvision::inspect_device(config.device));
            return 0;
        }
        if (!frames || !cycles || !timeout)
        {
            throw rkvision::CameraError("frames/cycles/timeout must be positive");
        }
        Lock lock;
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        for (unsigned cycle = 0; cycle < cycles && !interrupted; ++cycle)
        {
            auto camera = rkvision::CameraSession::start(config);
            info(camera->device());
            const auto start = std::chrono::steady_clock::now();
            auto last_progress = start;
            std::uint64_t count = 0, bytes = 0, errors = 0, gaps = 0, generation = 0;
            std::uint32_t previous = 0;
            std::int64_t first_stamp = 0, last_stamp = 0;
            bool monotonic = true;
            std::vector<double> intervals;
            while (count < frames && !interrupted)
            {
                try
                {
                    auto frame = camera->next(static_cast<int>(std::min(timeout, 100U)));
                    last_progress = std::chrono::steady_clock::now();
                    const auto& f = frame.info();
                    generation = f.generation;
                    if (count)
                    {
                        const auto delta = static_cast<std::uint32_t>(f.sequence - previous);
                        if (delta > 1 && delta < 0x80000000U)
                        {
                            gaps += delta - 1;
                        }
                        if (f.timestamp_us > last_stamp && intervals.size() < 65536)
                        {
                            intervals.push_back(static_cast<double>(f.timestamp_us - last_stamp)
                                                / 1000.0);
                        }
                    }
                    else
                    {
                        first_stamp = f.timestamp_us;
                    }
                    previous = f.sequence;
                    last_stamp = f.timestamp_us;
                    monotonic = monotonic
                                && ((f.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK)
                                    == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC);
                    if (f.flags & V4L2_BUF_FLAG_ERROR)
                    {
                        ++errors;
                    }
                    for (const auto& p : frame.planes())
                    {
                        bytes += p.bytes;
                    }
                    ++count;
                    if (trace)
                    {
                        std::cout << "{\"event\":\"frame\",\"generation\":" << f.generation
                                  << ",\"sequence\":" << f.sequence
                                  << ",\"timestamp_us\":" << f.timestamp_us
                                  << ",\"flags\":" << f.flags
                                  << ",\"planes\":" << frame.planes().size() << "}" << std::endl;
                    }
                }
                catch (const rkvision::CaptureTimeout&)
                {
                    if (std::chrono::steady_clock::now() - last_progress
                        >= std::chrono::milliseconds(timeout))
                    {
                        throw;
                    }
                }
            }
            camera->stop();
            const auto elapsed =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::sort(intervals.begin(), intervals.end());
            const double p95 =
                intervals.empty()
                    ? 0
                    : intervals[static_cast<std::size_t>((intervals.size() - 1) * 0.95)];
            std::cout << "{\"event\":\"summary\",\"cycle\":" << cycle
                      << ",\"generation\":" << generation << ",\"frames\":" << count
                      << ",\"bytes\":" << bytes << ",\"error_frames\":" << errors
                      << ",\"sequence_gaps\":" << gaps << ",\"elapsed_s\":" << elapsed
                      << ",\"wall_fps\":" << (elapsed > 0 ? count / elapsed : 0)
                      << ",\"timestamp_fps\":"
                      << (count > 1 && last_stamp > first_stamp
                              ? (count - 1) * 1000000.0 / (last_stamp - first_stamp)
                              : 0)
                      << ",\"timestamp_domain\":"
                      << json(monotonic ? "monotonic" : "driver-unknown")
                      << ",\"interval_ms_p95\":" << p95
                      << ",\"interval_samples_first_65536\":" << intervals.size()
                      << ",\"interrupted\":" << (interrupted ? "true" : "false") << "}"
                      << std::endl;
        }
        return interrupted ? 130 : 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "{\"event\":\"error\",\"message\":" << json(e.what()) << "}" << std::endl;
        return 1;
    }
}
