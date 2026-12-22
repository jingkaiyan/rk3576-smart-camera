#pragma once
#include "rkcam_trace.hpp"
#include <gst/gst.h>
namespace rkcam {
inline rkrobot::dmaipc::Packet identity(GstBuffer* b) noexcept {
    if(endpoint() && b && gst_buffer_n_memory(b)){
        auto* p=static_cast<const rkrobot::dmaipc::Packet*>(gst_mini_object_get_qdata(
            GST_MINI_OBJECT(gst_buffer_peek_memory(b,0)),g_quark_from_static_string("rk-trace-frame")));
        if(p) return *p;
    }
    return {};
}
inline void mark(Stage s,const rkrobot::dmaipc::Packet& p) noexcept {
    if(p.token) emit(s,p,getpid());
}
}
