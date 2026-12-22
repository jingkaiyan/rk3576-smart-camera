#include "aux_phase.hpp"
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <stdexcept>
#include <vector>

static void verify(unsigned rate, bool encoder)
{
    g_setenv("K7_AUX_RATE",rate==30?"30":"20",TRUE);
    auto* p=gst_parse_launch("appsrc name=shared_aux ! appsink name=out sync=false",nullptr);
    if(!p || !rkrobot::split_aux_phase(p,encoder))
        throw std::runtime_error("probe setup failed");
    auto* source=gst_bin_get_by_name(GST_BIN(p),"shared_aux");
    auto* sink=gst_bin_get_by_name(GST_BIN(p),"out");
    gst_element_set_state(p,GST_STATE_PLAYING);
    std::vector<guint64> kept;
    for(guint64 i=0;i<120;++i){
        if (i==31) continue;
        auto* b=gst_buffer_new();
        GST_BUFFER_OFFSET(b)=i;
        if (gst_app_src_push_buffer(GST_APP_SRC(source),b)!=GST_FLOW_OK)
            throw std::runtime_error("push");
        if(i%(60/rate)==unsigned(encoder)) kept.push_back(i);
    }
    gst_app_src_end_of_stream(GST_APP_SRC(source));
    for(auto i:kept){
        auto* s=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),GST_SECOND);
        if(!s || GST_BUFFER_OFFSET(gst_sample_get_buffer(s))!=i)
            throw std::runtime_error("incorrect phase after gap");
        gst_sample_unref(s);
    }
    if(gst_app_sink_try_pull_sample(GST_APP_SINK(sink),GST_SECOND)
       || !gst_app_sink_is_eos(GST_APP_SINK(sink)))
        throw std::runtime_error("extra sample or stall");
    gst_element_set_state(p,GST_STATE_NULL);
    gst_object_unref(source);
    gst_object_unref(sink);
    gst_object_unref(p);
}

int main(){
    gst_init(nullptr,nullptr);
    for(auto rate:{20u,30u})
        for(bool encoder:{false,true})
            verify(rate,encoder);
}
