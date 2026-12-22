#pragma once
#include "resource_governor.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rkrobot {
// One vote per fresh result, decisions once per second.
class SceneBudget {
    std::uint64_t last_=0;
    double x_=0,y_=0;
    bool tracked_=false;
    unsigned seen_=0, fast_=0, moving_=0, people_=0;
    unsigned quiet_=0, hold_=0, follow_=0;
public:
    void observe(std::uint64_t stamp,unsigned people,double x,double y,bool motion,double area) {
        if(!stamp || stamp<=last_) return;
        const auto dt=stamp-last_;
        const bool speed=tracked_ && people==1 && dt>=8000000 && dt<=160000000 &&
            std::hypot(x-x_,y-y_)>std::max(.012, .45*double(dt)/1e9);
        tracked_=people==1;
        last_=stamp; x_=x; y_=y;
        ++seen_;
        if(people) ++people_;
        if(motion) ++moving_;
        if(speed || (motion && area>=.055)) ++fast_;
    }
    unsigned finish() {
        if(fast_>=2) hold_=4;
        if(people_) follow_=3;
        quiet_=seen_ && !people_ && !moving_ ? std::min(6u,quiet_+1) : 0;
        const auto target=!seen_ ? 30u : hold_ ? 60u : follow_ ? 40u : quiet_>=6 ? 15u : 30u;
        if(hold_) --hold_;
        if(follow_) --follow_;
        seen_=people_=fast_=moving_=0;
        return target;
    }
};

struct VisionLoad {
    int ddr=-1, busy_io=-1, buffers=-1, npu=-1;
    ResourcePressure system=ResourcePressure::Normal;
};

class VisionAdmission {
    unsigned warnings_=0, healthy_=0, limit_=60;
public:
    const char* reason="normal";
    unsigned update(VisionLoad v) {
        const bool thin=v.buffers>=0 && v.buffers<=3;
        const bool critical=v.system==ResourcePressure::Critical ||
            (v.buffers>=0 && v.buffers<=1);
        if(critical || thin || v.ddr>=85 || v.busy_io>=80 || v.npu>=95 ||
           v.system!=ResourcePressure::Normal) {
            healthy_=0;
            if(critical || thin || ++warnings_>=2) {
                limit_=std::min(limit_,critical?15u:thin?20u:30u);
                warnings_=0;
                reason=thin?"buffer":critical?"critical":v.ddr>=85?"ddr":
                    v.busy_io>=80?"storage":v.npu>=95?"npu":"system";
            }
        } else {
            warnings_=0;
            if(v.ddr>=78 || v.busy_io>=65 || v.npu>=88 ||
                (v.buffers>=0 && v.buffers<=5)) healthy_=0;
            else if(limit_<60 && ++healthy_>=4) {
                limit_=60;
                reason="normal";
                healthy_=0;
            }
        }
        return limit_;
    }
};
} // namespace rkrobot
