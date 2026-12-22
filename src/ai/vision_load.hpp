#pragma once
#include "vision_policy.hpp"
#include "linux_resource_metrics.hpp"
#include <fstream>
#include <filesystem>
#include <sstream>
#include <cstdio>

namespace rkrobot {
class VisionSampler {
    ResourceGovernor governor_;
    LinuxResourceSampler sampler_;
    std::optional<std::uint64_t> busy_;
    std::string disk_;
    static std::string data_disk() {
        std::error_code ec;
        auto dev=std::filesystem::canonical("/dev/k7-data",ec);
        if(ec) return {};
        auto p=std::filesystem::canonical(std::filesystem::path("/sys/class/block")/dev.filename(),ec);
        if(ec) return {};
        return (p.parent_path()/"stat").string();
    }
public:
    VisionSampler(): disk_(data_disk()) {}
    VisionLoad sample(double seconds) {
        VisionLoad load;
        auto now=ResourceClock::now();
        governor_.observe(sampler_.read(),now);
        load.system=governor_.decision(now).pressure;
        std::string line;
        std::ifstream dmc("/sys/class/devfreq/dmc/load");
        if(std::getline(dmc,line)) {
            auto value=parse_dmc_load(line);
            if(value && value->busy_channel_percent<=100) load.ddr=int(value->busy_channel_percent);
        }
        std::ifstream npu("/sys/kernel/debug/rknpu/load");
        int a,b;
        if(std::getline(npu,line) &&
           std::sscanf(line.c_str(),"NPU load: Core0: %d%%, Core1: %d%%",&a,&b)==2 &&
           a>=0 && b>=0 && a<=100 && b<=100)
            load.npu=std::max(a,b);
        std::ifstream disk(disk_);
        std::uint64_t ms=0;
        for(int i=0;i<10;++i) if(!(disk>>ms)) break;
        if(disk) {
            if(busy_ && ms>=*busy_ && seconds>0)
                load.busy_io=int(std::min(100.,double(ms-*busy_)/(10.*seconds)));
            busy_=ms;
        } else busy_.reset();
        std::ifstream isp("/proc/rkisp-vir2");
        while(std::getline(isp,line)) {
            auto p=line.find("bufcnt:");
            int count;
            if(line.rfind("Output ",0)==0 && p!=std::string::npos &&
               std::sscanf(line.c_str()+p,"bufcnt:%d",&count)==1 && count>=0)
                load.buffers=load.buffers<0?count:std::min(load.buffers,count);
        }
        return load;
    }
};
} // namespace rkrobot
