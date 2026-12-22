#pragma once
#include <gst/gst.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <array>
#include <algorithm>

namespace rkrobot
{
// Both endpoints run as the board service in its private 0700 runtime directory.
inline const sockaddr_un echo_address{AF_UNIX, "/run/rk3576-monitor/playback.sock"};
struct PlaybackPacket
{
    guint64 start;
    short pcm[480];
};

inline guint64 sample_index(GstClockTime time)
{
    return gst_util_uint64_scale_round(time, 48000, GST_SECOND);
}

// The probe sees the stereo signal AFTER volume and resampling. Do not block
// the speaker if the microphone has been disabled or its service is restarting.
class SpeakerTap
{
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    GstSegment segment{};

    static GstPadProbeReturn observe(GstPad* pad, GstPadProbeInfo* info, gpointer ptr)
    {
        auto& tap = *static_cast<SpeakerTap*>(ptr);
        if (info->type & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM)
        {
            auto* event = GST_PAD_PROBE_INFO_EVENT(info);
            if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
                gst_event_copy_segment(event, &tap.segment);
            return GST_PAD_PROBE_OK;
        }
        auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (tap.fd < 0 || !GST_BUFFER_PTS_IS_VALID(buffer) || tap.segment.format != GST_FORMAT_TIME)
            return GST_PAD_PROBE_OK;
        const auto stamp = gst_segment_to_running_time(&tap.segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
        if (!GST_CLOCK_TIME_IS_VALID(stamp)) return GST_PAD_PROBE_OK;
        auto* sink = gst_pad_get_parent_element(pad);
        if (!sink) return GST_PAD_PROBE_OK;
        auto base = gst_element_get_base_time(sink);
        gst_object_unref(sink);
        // Non-live file playback can preroll before base time is assigned.
        if (!base || !GST_CLOCK_TIME_IS_VALID(base)) base = gst_util_get_timestamp() - stamp;
        GstMapInfo map{};
        if (!gst_buffer_map(buffer, &map, GST_MAP_READ)) return GST_PAD_PROBE_OK;
        const auto first = sample_index(base + stamp);
        for (gsize i = 0; i < map.size / 4; i += 480)
        {
            PlaybackPacket packet{};
            packet.start = first + i;
            auto count = std::min<gsize>(480, map.size / 4 - i);
            for (gsize j = 0; j < count; ++j)
            {
                const auto* frame = map.data + 4 * (i + j);
                const auto left = static_cast<short>(GST_READ_UINT16_LE(frame));
                const auto right = static_cast<short>(GST_READ_UINT16_LE(frame + 2));
                packet.pcm[j] = (int(left) + right) / 2;
            }
            if (sendto(tap.fd, &packet, sizeof(packet.start) + count * 2, MSG_DONTWAIT,
                       reinterpret_cast<const sockaddr*>(&echo_address), sizeof(echo_address)) < 0)
                break;
        }
        gst_buffer_unmap(buffer, &map);
        return GST_PAD_PROBE_OK;
    }

  public:
    ~SpeakerTap() { if (fd >= 0) close(fd); }
    static void attach(GstPad* pad)
    {
        auto mask = GstPadProbeType(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM);
        gst_pad_add_probe(pad, mask, observe, new SpeakerTap,
                          [](gpointer p) { delete static_cast<SpeakerTap*>(p); });
    }
};

class PlaybackReference
{
    // ALSA can accept buffers well ahead of their render time. Use absolute
    // sample tags to distinguish valid spans from holes and previous ring laps.
    static constexpr unsigned capacity = 48000;
    std::array<short, capacity> ring{};
    std::array<guint64, capacity> tags{};
    int fd = -1;

  public:
    PlaybackReference()
    {
        fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) return;
        if (bind(fd, reinterpret_cast<const sockaddr*>(&echo_address), sizeof(echo_address)) < 0)
        {
            close(fd);
            fd = -1;
            g_warning("Live echo reference unavailable");
        }
    }
    ~PlaybackReference()
    {
        if (fd < 0) return;
        close(fd);
        unlink(echo_address.sun_path);
    }

    bool read(guint64 start, short* frame)
    {
        if (fd < 0) return false;
        PlaybackPacket packet{};
        for (int n = 0; n < 96; ++n)
        {
            const auto size = recv(fd, &packet, sizeof(packet), MSG_DONTWAIT);
            if (size < 10) break;
            const unsigned count = (size - sizeof(packet.start)) / 2;
            for (unsigned i = 0; i < count; ++i)
            {
                auto slot = (packet.start + i) % capacity;
                tags[slot] = packet.start + i;
                ring[slot] = packet.pcm[i];
            }
        }
        bool present = false;
        for (unsigned i = 0; i < 480; ++i)
        {
            auto slot = (start + i) % capacity;
            bool valid = tags[slot] == start + i;
            frame[i] = valid ? ring[slot] : 0;
            present |= valid;
        }
        return present;
    }
};
} // namespace rkrobot
