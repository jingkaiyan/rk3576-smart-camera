#include "rkcam_encoder_trace.hpp"
#include <gst/gst.h>
#include <atomic>

// Real DMA IPC source, synthetic output timestamps. No codec or hardware.
int main(int argc,char** argv) {
    if(argc!=2) return 1;
    g_setenv("RKROBOT_DMA_SOCKET",argv[1],TRUE);
    gst_init(nullptr,nullptr);
    if(!rkrobot::dmaipc::register_source()) return 2;
    GError* error=nullptr;
    auto* pipeline=gst_parse_launch(
        "rkdmaipcsrc width=1920 height=1080 framerate=60 ! "
        "fakesink name=test signal-handoffs=true sync=false async=false enable-last-sample=false",
        &error);
    if(error || !pipeline) return 3;
    auto* sink=gst_bin_get_by_name(GST_BIN(pipeline),"test");
    struct Test {
        rkcam::EncoderTrace tracker;
        std::atomic<unsigned> n{0};
    } t;
    auto sample=+[](GstElement*,GstBuffer* buf,GstPad*,gpointer data){
        auto& test=*static_cast<Test*>(data);
        test.tracker.trace(buf,false);
        auto* output=gst_buffer_new();
        GST_BUFFER_PTS(output)=GST_BUFFER_PTS(buf);
        if(test.n==2) test.tracker.trace(buf,false);
        test.tracker.trace(output,true);
        gst_buffer_unref(output);
        ++test.n;
    };
    g_signal_connect(sink,"handoff",G_CALLBACK(sample),&t);
    gst_object_unref(sink);
    gst_element_set_state(pipeline,GST_STATE_PLAYING);
    for(int i=0;i<500 && t.n<60;++i) g_usleep(5000);
    gst_element_set_state(pipeline,GST_STATE_NULL);
    gst_object_unref(pipeline);
    return t.n>=60 ? 0 : 4;
}
