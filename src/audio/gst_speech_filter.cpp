#include "gst_speech_filter.hpp"
#include "realtime_speech_filter.hpp"
#include "speaker_reference.hpp"
#include <gst/gst.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace
{
constexpr GstClockTime sample_time(std::uint64_t samples)
{
    return samples / 48000 * GST_SECOND + samples % 48000 * GST_SECOND / 48000;
}

constexpr GstClockTime filter_latency = 20 * GST_MSECOND; // framing + measured algorithm delay
constexpr const char* caps_text =
    "audio/x-raw,format=S16LE,rate=48000,channels=1,layout=interleaved";

struct StreamState
{
    rkrobot::RealtimeSpeechFilter filter{
        g_strcmp0(g_getenv("RKROBOT_MIC_PROFILE"), "k7-live") == 0
            ? rkrobot::SpeechInputProfile::k7_live
            : g_strcmp0(g_getenv("RKROBOT_MIC_PROFILE"), "k7-analog") == 0
            ? rkrobot::SpeechInputProfile::k7_analog
            : rkrobot::SpeechInputProfile::standard};
    GstClockTime origin{GST_CLOCK_TIME_NONE};
    bool caps_valid{false};
    bool discont{true};
    const bool trace{g_getenv("RKROBOT_TRACE_PCM") != nullptr};
    guint64 previous_input_end{GST_BUFFER_OFFSET_NONE};

    std::unique_ptr<rkrobot::PlaybackReference> speaker;
    guint64 capture_base{};
    unsigned active_frames = 0;

    StreamState()
    {
        if (g_strcmp0(g_getenv("RKROBOT_MIC_PROFILE"), "k7-live") != 0) return;
        speaker = std::make_unique<rkrobot::PlaybackReference>();
        filter.playback = [this](guint64 offset, short* pcm) {
            if (!GST_CLOCK_TIME_IS_VALID(origin) || !capture_base) return false;
            const auto start = rkrobot::sample_index(capture_base + origin) + offset;
            // Send a slightly leading reference to the causal echo filter.
            if (!speaker->read(start + 480, pcm)) return false;
            if (++active_frames % 100 == 0)
                g_print("event=live_echo frames=%u reduction_db=%.1f gain=%.2f\n",
                        active_frames, filter.echo_reduction_db(), filter.gain());
            return true;
        };
    }

    void reset()
    {
        filter.reset();
        origin = GST_CLOCK_TIME_NONE;
        discont = true;
        previous_input_end = GST_BUFFER_OFFSET_NONE;
    }
};
} // namespace

typedef struct _GstRkSpeechFilter
{
    GstElement parent;
    GstPad* sink;
    GstPad* src;
    StreamState* stream;
} GstRkSpeechFilter;

typedef struct _GstRkSpeechFilterClass
{
    GstElementClass parent;
} GstRkSpeechFilterClass;
G_DEFINE_TYPE(GstRkSpeechFilter, gst_rk_speech_filter, GST_TYPE_ELEMENT)

namespace
{
GstFlowReturn emit_samples(GstRkSpeechFilter* self,
                           const std::int16_t* data,
                           std::size_t count,
                           std::uint64_t offset)
{
    auto* output = gst_buffer_new_allocate(nullptr, count * 2, nullptr);
    if (!output)
    {
        return GST_FLOW_ERROR;
    }
    GstMapInfo map{};
    if (!gst_buffer_map(output, &map, GST_MAP_WRITE))
    {
        gst_buffer_unref(output);
        return GST_FLOW_ERROR;
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        GST_WRITE_UINT16_LE(map.data + 2 * i, static_cast<std::uint16_t>(data[i]));
    }
    gst_buffer_unmap(output, &map);
    GST_BUFFER_PTS(output) = self->stream->origin + sample_time(offset);
    GST_BUFFER_DURATION(output) = sample_time(offset + count) - sample_time(offset);
    GST_BUFFER_OFFSET(output) = offset;
    GST_BUFFER_OFFSET_END(output) = offset + count;
    if (self->stream->discont)
    {
        GST_BUFFER_FLAG_SET(output, GST_BUFFER_FLAG_DISCONT);
    }
    const auto result = gst_pad_push(self->src, output);
    if (result == GST_FLOW_OK)
    {
        self->stream->discont = false;
    }
    return result;
}

struct InputBuffer
{
    GstBuffer* buffer;
    GstMapInfo map{};
    bool mapped{false};

    explicit InputBuffer(GstBuffer* value)
        : buffer(value)
    {
    }

    ~InputBuffer()
    {
        if (mapped)
        {
            gst_buffer_unmap(buffer, &map);
        }
        gst_buffer_unref(buffer);
    }

    InputBuffer(const InputBuffer&) = delete;
    InputBuffer& operator=(const InputBuffer&) = delete;
};

GstFlowReturn chain(GstPad*, GstObject* parent, GstBuffer* buffer)
{
    auto* self = reinterpret_cast<GstRkSpeechFilter*>(parent);
    InputBuffer input(buffer);
    try
    {
        if (!self->stream || !self->stream->caps_valid)
        {
            return GST_FLOW_NOT_NEGOTIATED;
        }
        auto& state = *self->stream;
        if (state.trace && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT))
        {
            g_printerr("PCM input DISCONT pts=%" G_GUINT64_FORMAT " offset=%" G_GUINT64_FORMAT
                       " prior_end=%" G_GUINT64_FORMAT " pending=%" G_GUINT64_FORMAT "\n",
                       GST_BUFFER_PTS(buffer),
                       GST_BUFFER_OFFSET(buffer),
                       state.previous_input_end,
                       state.filter.input_samples() - state.filter.output_samples());
        }
        if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT))
        {
            state.reset();
        }
        const auto incoming = GST_BUFFER_PTS(buffer);
        const auto offset = GST_BUFFER_OFFSET(buffer);
        const auto end = GST_BUFFER_OFFSET_END(buffer);
        const bool sample_offsets = offset != GST_BUFFER_OFFSET_NONE
                                    && end != GST_BUFFER_OFFSET_NONE && end >= offset
                                    && end - offset == gst_buffer_get_size(buffer) / 2
                                    && gst_buffer_get_size(buffer) % 2 == 0;
        if (GST_CLOCK_TIME_IS_VALID(state.origin) && GST_CLOCK_TIME_IS_VALID(incoming))
        {
            const auto expected = state.origin + sample_time(state.filter.input_samples());
            const auto gap = incoming > expected ? incoming - expected : expected - incoming;
            const bool previous_offset = state.previous_input_end != GST_BUFFER_OFFSET_NONE;
            const bool contiguous =
                sample_offsets && previous_offset && offset == state.previous_input_end;
            // A bounded timestamp correction is not missing PCM. Resetting the
            // DSP here discards its one-frame lookahead even though all sample
            // offsets are contiguous. Keep the sample timeline in that case.
            // Real sample gaps, explicit DISCONT and hard time jumps still reset.
            if ((sample_offsets && previous_offset && !contiguous)
                || (gap > 2 * GST_MSECOND && (!contiguous || gap > filter_latency)))
            {
                if (state.trace)
                {
                    g_printerr("PCM timestamp RESET incoming=%" G_GUINT64_FORMAT
                               " expected=%" G_GUINT64_FORMAT " offset=%" G_GUINT64_FORMAT
                               " prior_end=%" G_GUINT64_FORMAT " pending=%" G_GUINT64_FORMAT "\n",
                               incoming,
                               expected,
                               GST_BUFFER_OFFSET(buffer),
                               state.previous_input_end,
                               state.filter.input_samples() - state.filter.output_samples());
                }
                state.reset();
            }
        }
        if (!GST_CLOCK_TIME_IS_VALID(state.origin))
        {
            state.capture_base = gst_element_get_base_time(GST_ELEMENT(self));
            state.origin = GST_BUFFER_PTS(buffer);
            if (!GST_CLOCK_TIME_IS_VALID(state.origin))
            {
                throw std::runtime_error("missing audio timestamp");
            }
        }
        state.previous_input_end = sample_offsets ? end : GST_BUFFER_OFFSET_NONE;
        input.mapped = gst_buffer_map(buffer, &input.map, GST_MAP_READ);
        if (!input.mapped || input.map.size % 2)
        {
            throw std::runtime_error("invalid PCM16 buffer");
        }
        GstFlowReturn flow = GST_FLOW_OK;
        const auto emit = [&](const std::int16_t* samples, std::size_t count, std::uint64_t offset)
        {
            flow = emit_samples(self, samples, count, offset);
            return flow == GST_FLOW_OK;
        };
        std::array<std::int16_t, 480> samples{};
        for (std::size_t offset = 0; offset < input.map.size / 2;)
        {
            const auto count = std::min(samples.size(), input.map.size / 2 - offset);
            for (std::size_t i = 0; i < count; ++i)
            {
                samples[i] = static_cast<std::int16_t>(
                    GST_READ_UINT16_LE(input.map.data + 2 * (offset + i)));
            }
            if (!state.filter.push(samples.data(), count, emit))
            {
                return flow;
            }
            offset += count;
        }
        return GST_FLOW_OK;
    }
    catch (const std::exception& error)
    {
        GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Speech denoising failed"), ("%s", error.what()));
        return GST_FLOW_ERROR;
    }
}

bool valid_caps(GstCaps* caps)
{
    if (!gst_caps_is_fixed(caps) || gst_caps_get_size(caps) != 1)
    {
        return false;
    }
    auto* structure = gst_caps_get_structure(caps, 0);
    int rate = 0, channels = 0;
    const auto* format = gst_structure_get_string(structure, "format");
    const auto* layout = gst_structure_get_string(structure, "layout");
    return gst_structure_has_name(structure, "audio/x-raw")
           && gst_structure_get_int(structure, "rate", &rate) && rate == 48000
           && gst_structure_get_int(structure, "channels", &channels) && channels == 1 && format
           && std::strcmp(format, "S16LE") == 0 && layout
           && std::strcmp(layout, "interleaved") == 0;
}

gboolean sink_event(GstPad*, GstObject* parent, GstEvent* event)
{
    auto* self = reinterpret_cast<GstRkSpeechFilter*>(parent);
    try
    {
        if (self->stream)
        {
            auto& state = *self->stream;
            switch (GST_EVENT_TYPE(event))
            {
            case GST_EVENT_CAPS:
            {
                GstCaps* caps = nullptr;
                gst_event_parse_caps(event, &caps);
                state.caps_valid = valid_caps(caps);
                if (!state.caps_valid)
                {
                    throw std::runtime_error("requires mono 48kHz S16LE");
                }
                break;
            }
            case GST_EVENT_SEGMENT:
            {
                const GstSegment* segment = nullptr;
                gst_event_parse_segment(event, &segment);
                if (segment->format != GST_FORMAT_TIME || segment->rate != 1.0)
                {
                    throw std::runtime_error("requires forward TIME segment");
                }
                state.reset();
                break;
            }
            case GST_EVENT_GAP:
            case GST_EVENT_FLUSH_STOP:
                state.reset();
                break;
            case GST_EVENT_STREAM_START:
                state.reset();
                state.caps_valid = false;
                break;
            case GST_EVENT_EOS:
            {
                GstFlowReturn flow = GST_FLOW_OK;
                const auto emit =
                    [&](const std::int16_t* samples, std::size_t count, std::uint64_t offset)
                {
                    flow = emit_samples(self, samples, count, offset);
                    return flow == GST_FLOW_OK;
                };
                if (!state.filter.finish(emit))
                {
                    throw std::runtime_error("audio drain rejected");
                }
                break;
            }
            default:
                break;
            }
        }
        return gst_pad_push_event(self->src, event);
    }
    catch (const std::exception& error)
    {
        gst_event_unref(event);
        GST_ELEMENT_ERROR(
            self, STREAM, FAILED, ("Speech filter event failed"), ("%s", error.what()));
        return FALSE;
    }
}

gboolean src_query(GstPad* pad, GstObject* parent, GstQuery* query)
{
    auto* self = reinterpret_cast<GstRkSpeechFilter*>(parent);
    if (GST_QUERY_TYPE(query) != GST_QUERY_LATENCY)
    {
        return gst_pad_query_default(pad, parent, query);
    }
    if (!gst_pad_peer_query(self->sink, query))
    {
        return FALSE;
    }
    gboolean live = FALSE;
    GstClockTime minimum = 0, maximum = GST_CLOCK_TIME_NONE;
    gst_query_parse_latency(query, &live, &minimum, &maximum);
    minimum = std::min(minimum, GST_CLOCK_TIME_NONE - 1 - filter_latency) + filter_latency;
    if (maximum != GST_CLOCK_TIME_NONE)
    {
        maximum = std::min(maximum, GST_CLOCK_TIME_NONE - 1 - filter_latency) + filter_latency;
    }
    gst_query_set_latency(query, live, minimum, maximum);
    return TRUE;
}

GstStateChangeReturn change_state(GstElement* element, GstStateChange transition)
{
    auto* self = reinterpret_cast<GstRkSpeechFilter*>(element);
    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED)
    {
        try
        {
            self->stream = new StreamState();
        }
        catch (const std::exception& error)
        {
            GST_ELEMENT_ERROR(
                self, RESOURCE, FAILED, ("Speech denoiser unavailable"), ("%s", error.what()));
            return GST_STATE_CHANGE_FAILURE;
        }
    }
    const auto result =
        GST_ELEMENT_CLASS(gst_rk_speech_filter_parent_class)->change_state(element, transition);
    if (transition == GST_STATE_CHANGE_PAUSED_TO_READY || result == GST_STATE_CHANGE_FAILURE)
    {
        delete self->stream;
        self->stream = nullptr;
    }
    return result;
}

void finalize(GObject* object)
{
    auto* self = reinterpret_cast<GstRkSpeechFilter*>(object);
    delete self->stream;
    G_OBJECT_CLASS(gst_rk_speech_filter_parent_class)->finalize(object);
}
} // namespace

static void gst_rk_speech_filter_class_init(GstRkSpeechFilterClass* klass)
{
    auto* element = GST_ELEMENT_CLASS(klass);
    element->change_state = change_state;
    G_OBJECT_CLASS(klass)->finalize = finalize;
    gst_element_class_set_static_metadata(element,
                                          "RK speech denoiser",
                                          "Filter/Audio",
                                          "Mono PCM16 denoising with sample timeline preservation",
                                          "RK3576 project");
    static GstStaticPadTemplate sink =
        GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(caps_text));
    static GstStaticPadTemplate src =
        GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(caps_text));
    gst_element_class_add_static_pad_template(element, &sink);
    gst_element_class_add_static_pad_template(element, &src);
}

static void gst_rk_speech_filter_init(GstRkSpeechFilter* self)
{
    auto* klass = GST_ELEMENT_GET_CLASS(self);
    self->stream = nullptr;
    self->sink =
        gst_pad_new_from_template(gst_element_class_get_pad_template(klass, "sink"), "sink");
    self->src = gst_pad_new_from_template(gst_element_class_get_pad_template(klass, "src"), "src");
    gst_pad_set_chain_function(self->sink, chain);
    gst_pad_set_event_function(self->sink, sink_event);
    gst_pad_set_query_function(self->src, src_query);
    gst_element_add_pad(GST_ELEMENT(self), self->sink);
    gst_element_add_pad(GST_ELEMENT(self), self->src);
}

namespace rkrobot
{
void register_speech_filter()
{
    static std::once_flag once;
    std::call_once(
        once,
        []
        {
            if (!gst_element_register(
                    nullptr, "rkspeechdenoise", GST_RANK_NONE, gst_rk_speech_filter_get_type()))
            {
                throw std::runtime_error("speech denoiser factory registration failed");
            }
        });
}
} // namespace rkrobot
