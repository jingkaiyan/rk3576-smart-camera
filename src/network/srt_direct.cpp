// One lease per active profile. Never import camera DMA buffers into the network worker.
#include <gst/app/gstappsink.h>
#include <srt/srt.h>
#include <array>
#include <algorithm>
#include <arpa/inet.h>
#include <unistd.h>
#include <sys/un.h>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <mutex>
#include <cstdlib>
#include <stdexcept>

namespace {
struct Lease {
    long long until{};
    int height{};
    std::string key;
    bool read() {
        return (std::ifstream("/run/rk3576-srt/direct") >> until >> height >> key)
            && until > g_get_monotonic_time() && key.size()==48
            && (height==2160 || height==1080 || height==720);
    }
};
void check(int result) {
    if (result<0) throw std::runtime_error(srt_getlasterror_str());
}
void option(int fd,SRT_SOCKOPT id,int value) {
    check(srt_setsockflag(fd,id,&value,sizeof(value)));
}
std::mutex guard;
std::vector<int> peers;
void accept_loop(int server,int limit) {
    for (;;) {
        int fd=srt_accept(server,nullptr,nullptr);
        if (fd<0) _exit(1);
        bool block=false;
        std::lock_guard<std::mutex> lock(guard);
        if (static_cast<int>(peers.size())>=limit ||
            srt_setsockflag(fd,SRTO_SNDSYN,&block,sizeof(block))<0)
            srt_close(fd);
        else peers.push_back(fd);
    }
}
// Recover the 33-bit PTS at PES boundaries without mapping camera surfaces.
void trace_video(const unsigned char* p, int length){
    for(int i=0;i+188<=length;i+=188,p+=188){
        if(p[0]!=0x47 || !(p[1]&0x40) || !(p[3]&0x10))continue;
        int pos=(p[3]&0x20)?5+p[4]:4;
        if(pos+14>188)continue;
        const auto* h=p+pos;
        if(h[0] || h[1] || h[2]!=1 || (h[3]&0xf0)!=0xe0 || !(h[7]&0x80) || h[8]<5)continue;
        const auto* q=h+9;
        unsigned long long pts=((q[0]&14ULL)<<29)|(q[1]<<22)|((q[2]&254)<<14)|(q[3]<<7)|(q[4]>>1);
        g_printerr("g4_video pts90=%llu mono_us=%lld wall_us=%lld\n",pts,
            static_cast<long long>(g_get_monotonic_time()),static_cast<long long>(g_get_real_time()));
    }
}
void send_all(const char* data,int length) {
    static const bool trace=g_getenv("K7_FRAME_STATS")!=nullptr;
    if(trace)trace_video(reinterpret_cast<const unsigned char*>(data),length);
    std::lock_guard<std::mutex> lock(guard);
    for(auto it=peers.begin();it!=peers.end();) {
        if(srt_sendmsg(*it,data,length,-1,1)!=length) {
            srt_close(*it);
            it=peers.erase(it);
        } else ++it;
    }
}
void serve(const Lease& active,int limit) {
    gst_init(nullptr,nullptr);
    check(srt_startup());
    int server=srt_create_socket();
    check(server);
    option(server,SRTO_PBKEYLEN,16);
    check(srt_setsockflag(server,SRTO_PASSPHRASE,active.key.data(),active.key.size()));
    option(server,SRTO_LATENCY,18);
    int64_t cap=active.height==2160 ? 5000000 : 1500000;
    check(srt_setsockflag(server,SRTO_MAXBW,&cap,sizeof(cap)));
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_port=htons(18983);
    check(srt_bind(server,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)));
    check(srt_listen(server,limit));
    std::string secret;
    if(!(std::ifstream("/data/device/substream.key")>>secret)) throw std::runtime_error("missing local key");
    int local=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if(local<0) _exit(1);
    sockaddr_un path{};
    path.sun_family=AF_UNIX;
    strcpy(path.sun_path,"/run/rk3576-srt/input");
    unlink(path.sun_path);
    if(bind(local,reinterpret_cast<sockaddr*>(&path),sizeof(path))) _exit(1);
    std::string graph="fdsrc do-timestamp=true fd="+std::to_string(local)
        +" ! video/mpegts,systemstream=true,packetsize=188 ! ";
    if(active.height!=2160) {
        graph+="tsdemux latency=0 name=d d. ! video/x-h265 ! queue leaky=downstream ! fakesink sync=false async=false "
               "d. ! audio/mpeg ! queue ! aacparse ! identity single-segment=true ! mux. "
               "srtsrc name=aux uri=srt://127.0.0.1:";
        graph+=active.height==720?"18982":"18981";
        graph+="?mode=caller latency=60 ! tsdemux latency=0 name=v "
               "v. ! video/x-h265 ! queue ! h265parse config-interval=-1 ! video/x-h265,stream-format=byte-stream,alignment=au ! "
               "identity single-segment=true ! mux. mpegtsmux name=mux alignment=7 ! ";
    }
    graph+="appsink name=out max-buffers=64 sync=false async=false";
    GError* error=nullptr;
    auto* pipeline=gst_parse_launch(graph.c_str(),&error);
    if(!pipeline || error) throw std::runtime_error(error?error->message:"pipeline");
    for(auto name:{"aux"}) {
        auto* src=gst_bin_get_by_name(GST_BIN(pipeline),name);
        if(src){ g_object_set(src,"passphrase",secret.c_str(),"pbkeylen",16,nullptr);gst_object_unref(src); }
    }
    auto* sink=GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline),"out"));
    if(gst_element_set_state(pipeline,GST_STATE_PLAYING)==GST_STATE_CHANGE_FAILURE) _exit(1);
    std::thread(accept_loop,server,limit).detach();
    auto next=g_get_monotonic_time();
    auto deadline=next+10000000;
    unsigned long long blocks=0;
    // 6 TS packets plus UDP, IP and SRT headers fit the 1280-byte tunnel.
    std::array<char,6*188> payload{};
    size_t used=0;
    for(;;) {
        auto now=g_get_monotonic_time();
        if(now>=next) {
            Lease live;
            if(!live.read() || live.key!=active.key || live.height!=active.height) _exit(0);
            if(now>deadline) _exit(1);
            next=now+200000;
            if(blocks) {
                std::vector<int> sockets;
                {
                    std::lock_guard<std::mutex> lock(guard);
                    sockets=peers;
                }
                // Only this worker closes connected peers. Do no I/O under guard.
                static unsigned pressure=0;
                static int queue=0,retry=0,kbps=0;
                static long long sampleAt=0;
                if(now>=sampleAt){
                    queue=retry=kbps=0;
                    for(int fd:sockets){
                        SRT_TRACEBSTATS stats{};
                        if(srt_bstats(fd,&stats,1)<0)continue;
                        queue=std::max(queue,stats.msSndBuf);
                        if(stats.pktSent>=100)
                            retry=std::max(retry,int(1000LL*stats.pktRetrans/stats.pktSent));
                        kbps=std::max(kbps,int(stats.mbpsSendRate*1000));
                    }
                    pressure=(queue>120 || retry>=50)?std::min(3u,pressure+1):0;
                    sampleAt=now+1000000;
                }
                std::ofstream("/run/rk3576-srt/ready.new")<<now<<" "<<active.height<<" "<<sockets.size()<<" "<<blocks<<" "<<active.key
                    <<" "<<queue<<" "<<retry<<" "<<kbps<<" "<<pressure;
                std::rename("/run/rk3576-srt/ready.new","/run/rk3576-srt/ready");
            }
        }
        auto* sample=gst_app_sink_try_pull_sample(sink,100*GST_MSECOND);
        if(!sample) { if(gst_app_sink_is_eos(sink)) _exit(1); continue; }
        auto* buf=gst_sample_get_buffer(sample);
        GstMapInfo map{};
        if(!gst_buffer_map(buf,&map,GST_MAP_READ)) _exit(1);
        for(size_t i=0;i<map.size;){
            auto n=std::min(payload.size()-used,map.size-i);
            std::memcpy(payload.data()+used,map.data+i,n);
            used+=n;
            i+=n;
            if(used==payload.size()){
                send_all(payload.data(),static_cast<int>(used));
                used=0;
            }
        }
        gst_buffer_unmap(buf,&map);
        gst_sample_unref(sample);
        ++blocks;
        deadline=now+3000000;
    }
}
}
int main(int argc,char** argv) {
    if(argc!=2) return 2;
    int limit=std::atoi(argv[1]);
    if(limit<1 || limit>64) return 2;
    Lease lease;
    while(!lease.read()) usleep(100000);
    try{serve(lease,limit);} catch(const std::exception& ex){std::cerr<<ex.what()<<std::endl;}
    return 1;
}
