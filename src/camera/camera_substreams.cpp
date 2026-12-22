// One ISP capture and one encoder per active viewing profile.
#include "gst_keyframe.hpp"
#include "rkcam_encoder_trace.hpp"
#include "dma_frame_ipc.hpp"
#include "aux_phase.hpp"
#include "media_diagnostics.hpp"
#include <gst/video/gstvideoencoder.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <csignal>
#include <fstream>
#include <iostream>
#include <string>

namespace {
volatile std::sig_atomic_t stopping = 0;
void interrupt(int) { stopping = 1; }

constexpr char reservation[] = "/run/rk3576-monitor/substream.bps";

void reserve_uplink(unsigned bps)
{
    // The primary publisher reads this in the same private runtime directory.
    const std::string tmp = std::string(reservation) + ".new";
    std::ofstream out(tmp);
    out << std::chrono::steady_clock::now().time_since_epoch().count() << ' ' << bps;
    out.close();
    if (out) std::rename(tmp.c_str(), reservation);
}

class Output {
  public:
    Output(unsigned height, unsigned maximum, unsigned minimum)
        : height_(height), maximum_(maximum), rate_(maximum, minimum) {}

    bool attach(GstElement* pipeline, GstElement* tee, const std::string& key, unsigned port)
    {
        const auto width = height_ == 720 ? 1280 : 1920;
        const std::string graph = "queue leaky=downstream max-size-buffers=2 ! valve name=gate drop=true"
            " ! mpph265enc name=enc max-pending=2 allow-unaligned-vstride=true max-reenc=0 width=" + std::to_string(width) + " height=" + std::to_string(height_)
            + " bps=" + std::to_string(maximum_) + " gop=15 ! h265parse config-interval=-1"
            " ! mpegtsmux alignment=7 pat-interval=4500 pmt-interval=4500"
            " ! queue name=network_queue max-size-buffers=0 max-size-bytes=4194304 max-size-time=300000000"
            " ! srtsink name=transport uri=srt://:" + std::to_string(port)
            + "?mode=listener wait-for-connection=false latency=120 sync=false async=false";
        GError* error = nullptr;
        bin_ = gst_parse_bin_from_description(graph.c_str(), TRUE, &error);
        if (error || !bin_) {
            std::cerr << (error ? error->message : "substream unavailable") << '\n';
            g_clear_error(&error);
            if (bin_) gst_object_unref(bin_);
            return false;
        }
        gst_bin_add(GST_BIN(pipeline), bin_);
        if (!gst_element_link(tee, bin_)) return false;
        gate_ = gst_bin_get_by_name(GST_BIN(bin_), "gate");
        encoder_ = gst_bin_get_by_name(GST_BIN(bin_), "enc");
        if(rkcam::endpoint()){
            for(bool output : {false,true}){
                auto* probe_pad=gst_element_get_static_pad(encoder_,output?"src":"sink");
                gst_pad_add_probe(probe_pad,GST_PAD_PROBE_TYPE_BUFFER,
                    [](GstPad* pad,GstPadProbeInfo* info,gpointer data){
                        auto* self=static_cast<Output*>(data);
                        self->trace_.trace(GST_PAD_PROBE_INFO_BUFFER(info),
                                           GST_PAD_DIRECTION(pad)==GST_PAD_SRC);
                        return GST_PAD_PROBE_OK;
                    },this,nullptr);
                gst_object_unref(probe_pad);
            }
        }
        auto* transport = gst_bin_get_by_name(GST_BIN(bin_), "transport");
        g_object_set(transport, "passphrase", key.c_str(), "pbkeylen", 16, nullptr);
        g_signal_connect(transport, "caller-added", G_CALLBACK(connected), this);
        g_signal_connect(transport, "caller-removed", G_CALLBACK(disconnected), this);
        gst_object_unref(transport);
        auto* pad = gst_element_get_static_pad(gate_, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, thin_raw, this, nullptr);
        gst_object_unref(pad);
        return true;
    }

    // The control thread owns the valve. Expired peers never keep MPP running.
    void refresh()
    {
        const bool network = callers_.load() > 0;
        const bool enabled = network;
        if (enabled != active_)
            g_object_set(gate_, "drop", !enabled, nullptr);
        if (network != network_active_) {
            rate_.new_attempt();
            half_rate_ = false;
            last_bytes_ = 0;
            GST_VIDEO_ENCODER_STREAM_LOCK(encoder_);
            g_object_set(encoder_, "bps", maximum_, nullptr);
            GST_VIDEO_ENCODER_STREAM_UNLOCK(encoder_);
        }
        if (network && !network_active_)
            rkrobot::request_video_keyframe(encoder_, ++sequence_);
        active_ = enabled;
        network_active_ = network;

    }

    unsigned update()
    {
        if (!network_active_) return 0;
        auto net = rkrobot::observe_stream_network(bin_, true);
        if (rkcam::endpoint())
            std::fprintf(stderr, "g2_net ns=%llu height=%u valid=%d bytes=%llu retrans=%llu queue_ns=%llu queue_bytes=%llu rtt_ms=%.3f\n",
                (unsigned long long)rkcam::now(),height_,int(net.srt_statistics),
                (unsigned long long)net.bytes,(unsigned long long)net.retransmissions,
                (unsigned long long)net.queue_time_ns,(unsigned long long)net.queue_bytes,net.rtt_ms);
        auto changed = rate_.observe(net, net.bytes > last_bytes_, std::chrono::steady_clock::now());
        last_bytes_ = net.bytes;
        if (changed) {
            GST_VIDEO_ENCODER_STREAM_LOCK(encoder_);
            g_object_set(encoder_, "bps", *changed, nullptr);
            GST_VIDEO_ENCODER_STREAM_UNLOCK(encoder_);
            half_rate_ = height_ == 720 && *changed < 800000;
            rkrobot::request_video_keyframe(encoder_, ++sequence_);
        }
        return rate_.bitrate();
    }

    ~Output()
    {
        if (gate_) gst_object_unref(gate_);
        if (encoder_) gst_object_unref(encoder_);
    }

  private:
    static GstPadProbeReturn thin_raw(GstPad*, GstPadProbeInfo*, gpointer data)
    {
        auto& out = *static_cast<Output*>(data);
        if (!out.half_rate_) return GST_PAD_PROBE_OK;
        out.skip_ = !out.skip_;
        return out.skip_ ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
    }
    static void connected(GstElement*, gint, gpointer, gpointer data)
    {
        auto& out = *static_cast<Output*>(data);
        out.callers_.fetch_add(1);
    }
    static void disconnected(GstElement*, gint, gpointer, gpointer data)
    {
        auto& out = *static_cast<Output*>(data);
        out.callers_.fetch_sub(1);
    }

    rkcam::EncoderTrace trace_;
    unsigned height_, maximum_, sequence_ = 0;
    rkrobot::NetworkRate rate_;
    std::atomic<int> callers_{0};
    std::atomic<bool> half_rate_{false};
    bool skip_ = false, active_ = false, network_active_ = false;
    guint64 last_bytes_ = 0;
    GstElement *bin_ = nullptr, *gate_ = nullptr, *encoder_ = nullptr;
};
}

int main(int argc, char** argv)
{
    std::signal(SIGTERM, interrupt);
    std::signal(SIGINT, interrupt);
    gst_init(&argc, &argv);
    if (argc != 3) {
        std::cerr << "usage: camera_substreams device passphrase-file\n";
        return 2;
    }
    std::string key;
    if (!std::getline(std::ifstream(argv[2]), key) || key.size() < 10 || key.size() > 79) return 2;
    const bool shared = g_getenv("K7_AUX_SOCKET") != nullptr;
    if (shared && !rkrobot::dmaipc::register_source()) return 1;
    const bool native720 = shared && g_strcmp0(g_getenv("K7_AUX_SIZE"), "720p") == 0;
    const std::string graph = (shared
        ? std::string("rkdmaipcsrc name=shared_aux auxiliary=true framerate=60 ") +
            (native720 ? "width=1280 height=720" : "width=1920 height=1080")
        : std::string("v4l2src io-mode=dmabuf device=") + argv[1])
        + " ! video/x-raw,format=NV12" + (native720 ? ",width=1280,height=720" : ",width=1920,height=1080")
        + " ! videorate drop-only=true ! video/x-raw,framerate="
        + (shared && rkrobot::aux_period() == 3 ? "20" : "30") + "/1 ! tee name=t";
    GError* error = nullptr;
    auto* pipeline = gst_parse_launch(graph.c_str(), &error);
    if (error || !pipeline) {
        std::cerr << (error ? error->message : "pipeline unavailable") << '\n';
        return 1;
    }
    if (shared && !rkrobot::split_aux_phase(pipeline, true)) {
        gst_object_unref(pipeline);
        return 1;
    }
    Output standard(1080, 4500000, 1500000), low(720, 1200000, 550000);
    auto* tee = gst_bin_get_by_name(GST_BIN(pipeline), "t");
    if ((!native720 && !standard.attach(pipeline, tee, key, 18981)) || !low.attach(pipeline, tee, key, 18982)) return 1;
    gst_object_unref(tee);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    auto* bus = gst_element_get_bus(pipeline);
    gint64 next_rate = 0;
    while (!stopping) {
        auto* msg = gst_bus_timed_pop_filtered(bus, 100 * GST_MSECOND,
            static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                gst_message_parse_error(msg, &error, nullptr);
                std::cerr << error->message << '\n';
                g_clear_error(&error);
            }
            gst_message_unref(msg);
            break;
        }
        if (!native720) standard.refresh();
        low.refresh();
        if (g_get_monotonic_time() < next_rate) continue;
        next_rate = g_get_monotonic_time() + G_USEC_PER_SEC;
        unsigned standard_bps = native720 ? 0 : standard.update();
        reserve_uplink(standard_bps + low.update());
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    reserve_uplink(0);
    return stopping ? 0 : 1;
}
