// Isolated G4 feedback -> Rockchip encoder check. No camera, microphone,
// network, project runtime sockets or output file. Emits counts only.
#include "viewer_budget.hpp"
#include <gst/app/gstappsink.h>
#include <gst/video/gstvideoencoder.h>
#include <iostream>
#include <stdexcept>
#include <vector>

int main(int argc,char**argv){
    gst_init(&argc,&argv);
    GError* error=nullptr;
    GstElement* p=gst_parse_launch(
        "videotestsrc is-live=true pattern=snow ! video/x-raw,format=NV12,width=320,height=192,framerate=15/1 ! "
        "mpph265enc name=enc bps=1200000 gop=15 max-reenc=0 max-pending=2 ! h265parse ! "
        "video/x-h265,alignment=au,stream-format=byte-stream ! appsink name=out sync=false max-buffers=3",
        &error);
    if(error || !p){std::cerr<<"pipeline unavailable: "<<(error?error->message:"unavailable")<<'\n';
        if(error)g_error_free(error);
        if(p)gst_object_unref(p);
        return 2;}
    GstElement *enc=gst_bin_get_by_name(GST_BIN(p),"enc"),*out=gst_bin_get_by_name(GST_BIN(p),"out");
    int result=0;
    try{
        if(gst_element_set_state(p,GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE)
            throw std::runtime_error("cannot start synthetic MPP pipeline");
        ViewerBudget policy;
        unsigned current=1200000;
        std::vector<unsigned> expected{1200000,600000,600000,1100000,1200000};
        long long simulated=10000000; // deterministic sample cadence, not measured wall-time
        for(size_t phase=0;phase<expected.size();++phase){
            auto feed=[&](const char* m){
                current=policy.update(simulated,simulated,"isolated-epoch",m,current,350000,1200000);
                simulated+=1000000;
            };
            if(phase==0)feed("0a1200a1500");
            if(phase==1){feed("1a650a680");feed("1a650a680");}
            if(phase==2){feed("2a900a1800");feed("2a900a1800");}
            if(phase==3){simulated+=5000000;feed("");}
            if(phase==4){simulated+=5000000;feed("");}
            if(current!=expected[phase])throw std::runtime_error("feedback target mismatch");
            guint actual=0;
            GST_VIDEO_ENCODER_STREAM_LOCK(enc);
            g_object_set(enc,"bps",current,nullptr);
            g_object_get(enc,"bps",&actual,nullptr);
            GST_VIDEO_ENCODER_STREAM_UNLOCK(enc);
            if(actual!=current)throw std::runtime_error("MPP bps readback differs");
            guint64 bytes=0; GstClockTime first=GST_CLOCK_TIME_NONE,last=GST_CLOCK_TIME_NONE;
            for(int i=0;i<30;++i){
                auto* sample=gst_app_sink_try_pull_sample(GST_APP_SINK(out),2*GST_SECOND);
                if(!sample)throw std::runtime_error("timed out waiting for coded HEVC AU");
                auto* b=gst_sample_get_buffer(sample);
                auto pts=GST_BUFFER_PTS(b);
                if(i>=5){if(first==GST_CLOCK_TIME_NONE)first=pts;last=pts;bytes+=gst_buffer_get_size(b);}
                gst_sample_unref(sample);
            }
            if(!bytes || last==GST_CLOCK_TIME_NONE || last<=first)throw std::runtime_error("no advancing encoded output");
            std::cout<<"phase="<<phase<<" target_bps="<<current<<" mpp_bps="<<actual
                     <<" measured_aus=25 bytes="<<bytes<<" pts_span_ms="<<(last-first)/GST_MSECOND<<std::endl;
        }
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';result=1;}
    gst_element_set_state(p,GST_STATE_NULL);
    gst_object_unref(out);gst_object_unref(enc);gst_object_unref(p);
    return result;
}
