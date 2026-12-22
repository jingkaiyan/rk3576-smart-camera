#include "encoded_pool.hpp"
#include <gst/app/gstappsink.h>
#include <alsa/asoundlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <fcntl.h>
#include <unistd.h>
#include <array>
#include <fstream>
#include <cstdio>
#include <stdexcept>
#include <cstring>
#include <cmath>

static void require(bool ok, const char *reason) {
    if (!ok) throw std::runtime_error(reason);
}
static void storage() {
    struct stat dev{}, dir{};
    struct statvfs fs{};
    require(!stat("/dev/k7-data",&dev) && S_ISBLK(dev.st_mode) &&
            !stat("/data",&dir) && dir.st_dev==dev.st_rdev &&
            !statvfs("/data",&fs) && fs.f_bavail*fs.f_frsize >= 8*1024*1024, "data mount/space");
    char path[]="/data/.k7-health-XXXXXX";
    int fd=mkstemp(path);
    require(fd>=0 && !unlink(path),"data create");
    std::array<unsigned char,4096> a{},b{};
    for(size_t i=0;i<a.size();++i) a[i]=(i*17+getpid())&255;
    require(write(fd,a.data(),a.size())==ssize_t(a.size()) && !fsync(fd),"data sync");
    posix_fadvise(fd,0,4096,POSIX_FADV_DONTNEED);
    require(pread(fd,b.data(),b.size(),0)==ssize_t(b.size()) && a==b && !close(fd),"data readback");
    puts("PASS data sync/readback");
}
#include "support/yocto/fhd60/release/live.inc"
static void audio_device() {
    for(auto side:{SND_PCM_STREAM_CAPTURE,SND_PCM_STREAM_PLAYBACK}) {
        snd_pcm_t *pcm=nullptr;
        int rc=snd_pcm_open(&pcm,"hw:CARD=rockchipes8388,DEV=0",side,SND_PCM_NONBLOCK); if (rc==-EBUSY && side==SND_PCM_STREAM_CAPTURE) { live_capture(); continue; } require(rc==0,"ES8388 open");
        snd_pcm_hw_params_t *p;
        snd_pcm_hw_params_alloca(&p);
        bool ok=snd_pcm_hw_params_any(pcm,p)>=0 &&
            !snd_pcm_hw_params_set_access(pcm,p,SND_PCM_ACCESS_RW_INTERLEAVED) &&
            !snd_pcm_hw_params_set_format(pcm,p,SND_PCM_FORMAT_S16_LE) &&
            !snd_pcm_hw_params_set_channels(pcm,p,2) &&
            !snd_pcm_hw_params_set_rate(pcm,p,48000,0) &&
            !snd_pcm_hw_params(pcm,p);
        snd_pcm_close(pcm);
        require(ok,"ES8388 PCM 48k stereo");
    }
    puts("PASS ES8388 capture/playback params (no start)");
}
static void stream(bool video) {
    GError *error=nullptr;
    const char *description=video?
        "appsrc name=shared_au is-live=true format=time caps=video/x-h265,stream-format=byte-stream,alignment=au ! h265parse ! mppvideodec ! appsink name=out sync=false max-buffers=2 drop=true":
        "audiotestsrc wave=silence samplesperbuffer=1024 num-buffers=20 ! audio/x-raw,format=S16LE,rate=48000,channels=1 ! voaacenc ! aacparse ! appsink name=out sync=false max-buffers=24";
    auto pipeline=gst_parse_launch(description,&error);
    require(pipeline && !error,error?error->message:"pipeline");
    auto sink=gst_bin_get_by_name(GST_BIN(pipeline),"out");
    require(sink,"appsink");
    if(video) rkrobot::subscribe_encoded_pool(pipeline,"k7-events-v1",true);
    require(gst_element_set_state(pipeline,GST_STATE_PLAYING)!=GST_STATE_CHANGE_FAILURE,"play");
    unsigned count=0;
    GstClockTime first=GST_CLOCK_TIME_NONE,last=GST_CLOCK_TIME_NONE;
    auto deadline=g_get_monotonic_time()+6000000;
    while(g_get_monotonic_time()<deadline && count<(video?30u:8u)) {
        auto sample=gst_app_sink_try_pull_sample(GST_APP_SINK(sink),300*GST_MSECOND);
        if(!sample){
            auto bus=gst_element_get_bus(pipeline);
            auto msg=gst_bus_pop_filtered(bus,GST_MESSAGE_ERROR);
            gst_object_unref(bus);
            if(msg){
                gst_message_parse_error(msg,&error,nullptr);
                throw std::runtime_error(error->message);
            }
            continue;
        }
        GstBuffer *buf=gst_sample_get_buffer(sample);
        auto caps=gst_sample_get_caps(sample);
        require(buf && caps && gst_buffer_get_size(buf)>0 && !GST_BUFFER_FLAG_IS_SET(buf,GST_BUFFER_FLAG_CORRUPTED),"empty/corrupt sample");
        auto fmt=gst_caps_get_structure(caps,0);
        int w=0,h=0;
        if(video) require(gst_structure_has_name(fmt,"video/x-raw") &&
            gst_structure_get_int(fmt,"width",&w) && gst_structure_get_int(fmt,"height",&h) &&
            w==1920 && h==1080,"invalid video caps");
        else require(gst_structure_has_name(fmt,"audio/mpeg") &&
            gst_structure_get_int(fmt,"mpegversion",&w) && w==4,"invalid AAC caps");
        auto t=GST_BUFFER_PTS(buf);
        require(GST_CLOCK_TIME_IS_VALID(t) && (!count || t>last),"PTS");
        if(!count) first=t;
        last=t;
        ++count;
        gst_sample_unref(sample);
    }
    gst_element_set_state(pipeline,GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipeline);
    require(count==(video?30u:8u),video?"HEVC timeout":"AAC timeout");
    printf("PASS %s frames=%u pts_span_ms=%llu\n",video?"1080p HEVC->MPP":"synthetic AAC",count,
        (unsigned long long)((last-first)/GST_MSECOND));
}
struct Reading { unsigned isp; double frame,input; };
static double number(const std::string& json,const char *name) {
    auto pos=json.find(name);
    require(pos!=std::string::npos,"missing AI field");
    auto start=json.c_str()+pos+strlen(name);
    char *end=nullptr;
    double n=strtod(start,&end);
    require(end!=start && (*end==',' || *end=='"' || *end=='}') && std::isfinite(n) && n>0,"invalid AI field");
    return n;
}
static Reading sample(){
    std::ifstream isp("/proc/rkisp-vir2");
    std::string line;
    unsigned frame=0;
    while(getline(isp,line)) {
        if(line.find("rkisp_mainpath")==std::string::npos || line.find("NV12 Size:1920x1080")==std::string::npos) continue;
        auto pos=line.find("frame:");
        if(pos!=std::string::npos && sscanf(line.c_str()+pos,"frame:%u",&frame)==1) break;
    }
    require(frame>0,"ISP mainpath");
    std::ifstream ai("/run/rk3576-monitor/people.json");
    require(bool(getline(ai,line)) && line.find("\"active\":true")!=std::string::npos &&
            line.find("\"ready\":true")!=std::string::npos && number(line,"\"size\":")==384 &&
            number(line,"\"inference\":")<500,"AI not ready");
    auto input=number(line,"\"input\":\"");
    double age=gst_util_get_timestamp()-input;
    require(age>=0 && age<750*GST_MSECOND,"stale AI");
    return {frame,number(line,"\"frame\":"),input};
}
static void check_progress(){
    auto a=sample();
    for(int i=0;i<3;++i){
        sleep(1);
        auto b=sample();
        require(b.isp>a.isp && b.isp-a.isp>=15,"ISP stalled");
        require(b.frame-a.frame>=3 && b.input>a.input,"AI stalled");
        printf("PASS isp_delta=%u inference_delta=%.0f\n",b.isp-a.isp,b.frame-a.frame);
        a=b;
    }
}
int main() {
    setbuf(stdout,nullptr);
    alarm(18);
    try {
        storage();
        audio_device();
        gst_init(nullptr,nullptr);
        stream(false);
        stream(true);
        check_progress();
        puts("PASS all local checks");
        return 0;
    } catch(const std::exception& e) {
        fprintf(stderr,"FAIL %s\n",e.what());
        return 1;
    }
}
