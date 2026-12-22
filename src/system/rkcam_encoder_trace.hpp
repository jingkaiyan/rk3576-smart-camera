#pragma once
#include "rkcam_trace.hpp"
#include <gst/gst.h>
#include <mutex>

namespace rkcam {
struct EncoderTrace {
    std::mutex trace_mutex;
    struct Stamp {
        GstClockTime pts=GST_CLOCK_TIME_NONE;
        rkrobot::dmaipc::Packet frame{};
    };
    std::array<Stamp,64> stamps{};
    unsigned cursor=0;
    bool stats=g_getenv("K7_FRAME_STATS")!=nullptr;
    void trace(GstBuffer* b,bool output)
    {
        if (!stats && !rkcam::endpoint()) return;
        auto pts=GST_BUFFER_PTS(b);
        std::lock_guard<std::mutex> lock(trace_mutex);
        if (GST_CLOCK_TIME_IS_VALID(pts) && !output && gst_buffer_n_memory(b)) {
            auto* p=static_cast<rkrobot::dmaipc::Packet*>(gst_mini_object_get_qdata(
                GST_MINI_OBJECT(gst_buffer_peek_memory(b,0)),g_quark_from_static_string("rk-trace-frame")));
            if (p) {
                auto& slot=stamps[cursor++ % stamps.size()];
                if (slot.pts!=GST_CLOCK_TIME_NONE)
                    rkcam::emit(rkcam::Unmatched,slot.frame,getpid(),2);
                slot={pts,*p};
                if(stats)g_printerr("g4_input seq=%u generation=%llu capture_ns=%llu enc_pts=%llu start_ns=%llu\n",
                    p->sequence,(unsigned long long)p->generation,(unsigned long long)p->timestamp_ns,
                    (unsigned long long)pts,(unsigned long long)rkcam::now());
                rkcam::emit(rkcam::Input,*p,getpid(),pts);
                return;
            }
        }
        if (GST_CLOCK_TIME_IS_VALID(pts) && output) {
            Stamp* match=nullptr;
            unsigned count=0;
            for(auto& s:stamps) if(s.pts==pts){
                s.pts=GST_CLOCK_TIME_NONE;
                match=&s;
                ++count;
            }
            if(count==1){
                if(stats)g_printerr("g4_output enc_pts=%llu done_ns=%llu\n",
                    (unsigned long long)pts,(unsigned long long)rkcam::now());
                rkcam::emit(rkcam::Output,match->frame,getpid(),pts);
                return;
            }
        }
        rkcam::emit(rkcam::Unmatched,{},getpid(),output);
    }
};
}
