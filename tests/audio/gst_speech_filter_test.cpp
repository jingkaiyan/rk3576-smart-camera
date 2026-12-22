#include "gst_speech_filter.hpp"
#include <gst/gst.h>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

GstClockTime time_at(std::uint64_t sample)
{
    return gst_util_uint64_scale(sample, GST_SECOND, 48000);
}

struct Capture
{
    std::vector<std::int16_t> samples;
    GstClockTime origin{5 * GST_SECOND};
    bool eos{false};
    bool caps{false};
    unsigned discontinuities{};
    bool valid{true};
};

GstFlowReturn collect(GstPad* pad, GstObject*, GstBuffer* buffer)
{
    auto& capture = *static_cast<Capture*>(gst_pad_get_element_private(pad));
    GstMapInfo map{};
    if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
    {
        gst_buffer_unref(buffer);
        return GST_FLOW_ERROR;
    }
    require(capture.caps, "PCM arrived before CAPS event");
    capture.discontinuities += GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT);
    const auto before = capture.samples.size();
    capture.valid &= GST_BUFFER_PTS(buffer) == capture.origin + time_at(before);
    for (std::size_t i = 0; i < map.size / 2; ++i)
    {
        capture.samples.push_back(static_cast<std::int16_t>(GST_READ_UINT16_LE(map.data + 2 * i)));
    }
    capture.valid &=
        GST_BUFFER_DURATION(buffer) == time_at(capture.samples.size()) - time_at(before);
    gst_buffer_unmap(buffer, &map);
    gst_buffer_unref(buffer);
    return GST_FLOW_OK;
}

gboolean collect_event(GstPad* pad, GstObject*, GstEvent* event)
{
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS)
    {
        static_cast<Capture*>(gst_pad_get_element_private(pad))->caps = true;
    }
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS)
    {
        static_cast<Capture*>(gst_pad_get_element_private(pad))->eos = true;
    }
    gst_event_unref(event);
    return TRUE;
}

gboolean source_query(GstPad*, GstObject*, GstQuery* query)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_LATENCY)
    {
        return FALSE;
    }
    gst_query_set_latency(query, TRUE, 3 * GST_MSECOND, GST_CLOCK_TIME_NONE);
    return TRUE;
}

struct Harness
{
    Capture capture;
    GstElement* filter{gst_element_factory_make("rkspeechdenoise", nullptr)};
    GstPad* source{gst_pad_new("test-source", GST_PAD_SRC)};
    GstPad* sink{gst_pad_new("test-sink", GST_PAD_SINK)};

    Harness()
    {
        require(filter != nullptr, "missing factory");
        gst_pad_set_element_private(sink, &capture);
        gst_pad_set_chain_function(sink, collect);
        gst_pad_set_event_function(sink, collect_event);
        gst_pad_set_query_function(source, source_query);
        gst_pad_set_active(source, TRUE);
        gst_pad_set_active(sink, TRUE);
        auto* input = gst_element_get_static_pad(filter, "sink");
        auto* output = gst_element_get_static_pad(filter, "src");
        const auto first = gst_pad_link(source, input);
        const auto second = gst_pad_link(output, sink);
        gst_object_unref(input);
        gst_object_unref(output);
        require(first == GST_PAD_LINK_OK && second == GST_PAD_LINK_OK, "pad link failed");
        require(gst_element_set_state(filter, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                "state failed");
        require(gst_pad_push_event(source, gst_event_new_stream_start("synthetic-test")),
                "stream start failed");
        auto* caps = gst_caps_from_string(
            "audio/x-raw,format=S16LE,rate=48000,channels=1,layout=interleaved");
        const auto accepted = gst_pad_push_event(source, gst_event_new_caps(caps));
        gst_caps_unref(caps);
        require(accepted, "caps failed");
        segment();
    }

    ~Harness()
    {
        gst_element_set_state(filter, GST_STATE_NULL);
        gst_pad_set_active(source, FALSE);
        gst_pad_set_active(sink, FALSE);
        gst_object_unref(source);
        gst_object_unref(sink);
        gst_object_unref(filter);
    }

    void segment()
    {
        GstSegment value;
        gst_segment_init(&value, GST_FORMAT_TIME);
        require(gst_pad_push_event(source, gst_event_new_segment(&value)), "segment failed");
    }

    void push(std::size_t count,
              std::uint64_t offset,
              bool discont = false,
              GstClockTime jitter = 0,
              bool sample_offsets = true)
    {
        auto* buffer = gst_buffer_new_allocate(nullptr, count * 2, nullptr);
        GstMapInfo map{};
        require(gst_buffer_map(buffer, &map, GST_MAP_WRITE), "input map failed");
        for (std::size_t i = 0; i < count; ++i)
        {
            GST_WRITE_UINT16_LE(map.data + i * 2, static_cast<std::uint16_t>((i + offset) % 1000));
        }
        gst_buffer_unmap(buffer, &map);
        GST_BUFFER_PTS(buffer) = capture.origin + time_at(offset) + jitter;
        if (sample_offsets)
        {
            GST_BUFFER_OFFSET(buffer) = offset;
            GST_BUFFER_OFFSET_END(buffer) = offset + count;
        }
        GST_BUFFER_DURATION(buffer) = time_at(offset + count) - time_at(offset);
        if (discont)
        {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
        }
        require(gst_pad_push(source, buffer) == GST_FLOW_OK, "input push failed");
    }
};

void sample_timeline_and_drain()
{
    Harness harness;
    std::size_t count = 0;
    for (std::size_t size : {1u, 7u, 479u, 480u, 481u, 55u})
    {
        harness.push(size, count);
        count += size;
    }
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "EOS failed");
    require(harness.capture.eos && harness.capture.samples.size() == count,
            "EOS lost or padded samples");
    require(harness.capture.valid, "PCM timestamp or duration has a gap");
}

void contiguous_samples_with_timestamp_jitter()
{
    Harness harness;
    harness.push(480, 0);
    harness.push(480, 480, false, 2100 * GST_USECOND);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "Jitter EOS failed");
    require(harness.capture.samples.size() == 960,
            "A timestamp correction discarded valid contiguous PCM samples");
    require(harness.capture.valid, "Continuous sample timeline was broken by PTS jitter");
}

void true_sample_gap_still_resets()
{
    Harness harness;
    harness.push(960, 0);
    const auto before = harness.capture.samples.size();
    harness.push(960, 1056);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "Gap EOS failed");
    require(harness.capture.discontinuities == 2 && !harness.capture.valid,
            "A real offset gap was silently smoothed over");
    require(before == 480, "Unexpected DSP lookahead baseline");
}

void hard_timestamp_jump_still_resets()
{
    Harness harness;
    harness.push(960, 0);
    harness.push(960, 960, false, 200 * GST_MSECOND);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "Jump EOS failed");
    require(harness.capture.discontinuities == 2 && !harness.capture.valid,
            "A hard clock jump with contiguous offsets was hidden");
}

void unknown_offsets_do_not_hide_clock_faults()
{
    Harness harness;
    harness.push(960, 0, false, 0, false);
    harness.push(960, 960, false, 2100 * GST_USECOND, false);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "Unknown-offset EOS failed");
    require(harness.capture.discontinuities == 2 && !harness.capture.valid,
            "Missing sample provenance bypassed the timestamp fault guard");
}

void explicit_discontinuity_still_resets()
{
    Harness harness;
    harness.push(960, 0);
    harness.push(960, 960, true);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "DISCONT EOS failed");
    require(harness.capture.discontinuities == 2 && !harness.capture.valid,
            "Continuous offsets overrode an explicit DISCONT event");
}

void flush_and_latency()
{
    Harness harness;
    auto* output = gst_element_get_static_pad(harness.filter, "src");
    auto* query = gst_query_new_latency();
    require(gst_pad_query(output, query), "latency query failed");
    gboolean live = FALSE;
    GstClockTime minimum = 0, maximum = 0;
    gst_query_parse_latency(query, &live, &minimum, &maximum);
    gst_query_unref(query);
    gst_object_unref(output);
    require(live && minimum == 23 * GST_MSECOND && maximum == GST_CLOCK_TIME_NONE,
            "processing latency was not propagated");
    harness.push(100, 0);
    require(harness.capture.samples.empty(), "lookahead frame escaped early");
    require(gst_pad_push_event(harness.source, gst_event_new_flush_start()), "flush start failed");
    require(gst_pad_push_event(harness.source, gst_event_new_flush_stop(TRUE)),
            "flush stop failed");
    harness.segment();
    harness.capture.origin = 9 * GST_SECOND;
    harness.push(1003, 0, true);
    require(gst_pad_push_event(harness.source, gst_event_new_eos()), "EOS after flush failed");
    require(harness.capture.samples.size() == 1003 && harness.capture.valid,
            "flush retained old audio");
}
} // namespace

int main()
{
    try
    {
        gst_init(nullptr, nullptr);
        rkrobot::register_speech_filter();
        sample_timeline_and_drain();
        flush_and_latency();
        contiguous_samples_with_timestamp_jitter();
        true_sample_gap_still_resets();
        hard_timestamp_jump_still_resets();
        unknown_offsets_do_not_hide_clock_faults();
        explicit_discontinuity_still_resets();
        gst_deinit();
        std::cout << "GStreamer speech filter contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
