#include <gst/gst.h>
#include <atomic>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace
{
struct File
{
    int fd;

    explicit File(const char* path)
        : fd(open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600))
    {
        if (fd < 0)
        {
            throw std::runtime_error("Fault output must be a new private file");
        }
    }

    ~File()
    {
        close(fd);
    }
};

struct Context
{
    GstClockTime delay;
    std::atomic<bool> failed{false};
};

GstPadProbeReturn shift_audio(GstPad*, GstPadProbeInfo* info, gpointer user)
{
    auto& context = *static_cast<Context*>(user);
    auto* buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    if (!buffer || !GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer))
        || GST_BUFFER_PTS(buffer) >= GST_CLOCK_TIME_NONE - context.delay)
    {
        context.failed = true;
        return GST_PAD_PROBE_DROP;
    }
    GST_BUFFER_PTS(buffer) += context.delay;
    if (GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DTS(buffer)))
    {
        if (GST_BUFFER_DTS(buffer) >= GST_CLOCK_TIME_NONE - context.delay)
        {
            context.failed = true;
            return GST_PAD_PROBE_DROP;
        }
        GST_BUFFER_DTS(buffer) += context.delay;
    }
    return GST_PAD_PROBE_OK;
}
} // namespace

int main(int argc, char** argv)
{
    GstElement* pipeline = nullptr;
    try
    {
        if (argc != 4)
        {
            throw std::runtime_error("Usage: reference_container_fault INPUT NEW_OUTPUT DELAY_MS");
        }
        std::size_t used = 0;
        const std::string value = argv[3];
        const auto delay = std::stoul(value, &used);
        if (used != value.size() || delay < 1 || delay > 250)
        {
            throw std::runtime_error("Delay must be 1..250 ms");
        }
        gst_init(nullptr, nullptr);
        File output(argv[2]);
        Context context{delay * GST_MSECOND};
        GError* error = nullptr;
        pipeline = gst_parse_launch("filesrc name=input ! qtdemux name=d "
                                    "d.video_0 ! queue ! h265parse ! "
                                    "video/x-h265,stream-format=hvc1,alignment=au ! mux.video_0 "
                                    "d.audio_0 ! queue ! aacparse name=audio_marks ! "
                                    "audio/mpeg,mpegversion=4,stream-format=raw ! mux.audio_0 "
                                    "mp4mux name=mux ! fdsink name=output sync=false",
                                    &error);
        const bool valid = pipeline && !error;
        g_clear_error(&error);
        if (!valid)
        {
            throw std::runtime_error("Fault remux graph unavailable");
        }
        auto* source = gst_bin_get_by_name(GST_BIN(pipeline), "input");
        g_object_set(source, "location", argv[1], nullptr);
        gst_object_unref(source);
        auto* sink = gst_bin_get_by_name(GST_BIN(pipeline), "output");
        g_object_set(sink, "fd", output.fd, nullptr);
        gst_object_unref(sink);
        auto* audio = gst_bin_get_by_name(GST_BIN(pipeline), "audio_marks");
        auto* pad = gst_element_get_static_pad(audio, "src");
        gst_object_unref(audio);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, shift_audio, &context, nullptr);
        gst_object_unref(pad);
        auto* bus = gst_element_get_bus(pipeline);
        const auto state = gst_element_set_state(pipeline, GST_STATE_PLAYING);
        auto* message = state == GST_STATE_CHANGE_FAILURE
                            ? nullptr
                            : gst_bus_timed_pop_filtered(
                                  bus,
                                  20 * GST_SECOND,
                                  static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        const bool complete = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
        if (message)
        {
            gst_message_unref(message);
        }
        gst_object_unref(bus);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        pipeline = nullptr;
        if (!complete || context.failed || fsync(output.fd) != 0)
        {
            throw std::runtime_error("Fault remux failed");
        }
        std::cout << "{\"created\":true,\"injected_audio_delay_ms\":" << delay << "}\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        if (pipeline)
        {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
        }
        std::cerr << error.what() << '\n';
        return 1;
    }
}
