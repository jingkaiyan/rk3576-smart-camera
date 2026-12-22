#pragma once
#include <algorithm>
#include <array>
#include <cstdint>

namespace rkrobot {
// One sample per distinct published result, fixed storage even during a stall.
struct AiObservations {
    std::array<unsigned, 252> age{};
    unsigned count=0, late=0;
    double work=0;
    void record(double ms, double prep_ms, double infer_ms) {
        ++age[static_cast<unsigned>(std::clamp(ms,0.,251.))];
        ++count;
        if (ms>120) ++late;
        // Two independent inference contexts, one serial preprocessing stage.
        work+=std::max(prep_ms,infer_ms/2.);
    }
    unsigned percentile(unsigned p) const {
        if (!count) return 251;
        unsigned sum=0;
        for (unsigned i=0;i<age.size();++i) {
            sum+=age[i];
            if (sum*100>=count*p) return i;
        }
        return 251;
    }
    double cost() const { return count ? work/count : 0.; }
};

struct EncoderWindow {
    std::uint64_t stamp{}, received{}, submitted{}, encoded{};
    bool good=false;
    bool observe(std::uint64_t now,std::uint64_t t,std::uint64_t r,
                 std::uint64_t s,std::uint64_t e) {
        if(!t || t>now || now-t>1500000000ULL) return good=false;
        if(t==stamp) return good;
        good=stamp && t>stamp && t-stamp<=2500000000ULL && r>=received
            && s>=submitted && e>=encoded && s>=e && s-e<=6
            && r-received<=s-submitted+1
            && double(e-encoded)*1e9>=58.5*double(t-stamp);
        stamp=t; received=r; submitted=s; encoded=e;
        return good;
    }
};

// The configured ceiling is never consumed by a failed probe.
class AiFrameBudget {
    unsigned rate_, limit_, healthy_=0, pressure_=0, cooldown_=0, penalty_=0, stable_=0;
    const char* reason_="startup";
    static unsigned lower(unsigned n) {
        return n>=60 ? 50 : n>=50 ? 40 : n>=40 ? 36 : n>=36 ? 30 : n>=30 ? 24 : 20;
    }
    static unsigned higher(unsigned n) {
        return n<24 ? 24 : n<30 ? 30 : n<36 ? 36 : n<40 ? 40 : n<50 ? 50 : 60;
    }
public:
    explicit AiFrameBudget(unsigned limit=30)
        :rate_(std::min(30u,limit)),limit_(std::min(60u,limit)) {}
    unsigned rate() const { return rate_; }
    unsigned ceiling() const { return limit_; }
    unsigned cooldown() const { return cooldown_; }
    const char* reason() const { return reason_; }

    // A decision window normally spans one second. Never credit long pauses
    // as multiple good windows. Age and service cost are in milliseconds.
    unsigned update(std::uint64_t gaps, std::uint64_t stale, unsigned late,
                    std::uint64_t results, bool ready, bool video_ok=true,
                    double seconds=1., unsigned age95=0, double cost=0.,
                    unsigned requested=60, bool responsive=false) {
        const unsigned cap=std::min(limit_,requested);
        if(rate_>cap && !gaps && video_ok && stale<2 && late<3) {
            rate_=cap; healthy_=pressure_=0; reason_="policy";
            return rate_;
        }
        const unsigned next=std::min(cap,rate_<20 ? 30u : responsive && rate_==30 ? 40u : higher(rate_));
        const bool severe=gaps>=3 || stale>=2 || late>=3;
        const bool hard=severe || gaps || !video_ok;
        const bool slow=seconds<=0 || seconds>2.5 || double(results)+2 < rate_*seconds;
        const bool load=cost*rate_>950.;
        const bool soft=!ready || stale || late || slow || age95>=100 || load;
        if (hard || soft) {
            healthy_=stable_=0;
            reason_=gaps?"capture_gap":!video_ok?"video":!ready?"not_ready":
                    stale?"expired":late || age95>=100?"age":load?"capacity":"throughput";
            if(!hard && ++pressure_<2) return rate_;
            pressure_=0;
            unsigned target=rate_;
            if((gaps || !video_ok) && rate_>30) target=30;
            else if(severe || (!hard && rate_>20)) target=lower(rate_);
            target=std::min(target,cap);
            if(target<rate_){
                cooldown_=std::min(24u,3u<<penalty_);
                penalty_=std::min(3u,penalty_+1);
                rate_=target;
            }
            return rate_;
        }
        pressure_=0;
        if(++stable_>=30) { penalty_=0; stable_=0; }
        if(cooldown_) {
            --cooldown_;
            reason_="cooldown";
            return rate_;
        }
        if(next>limit_ || next==rate_) { reason_="ceiling"; return rate_; }
        if(age95>80 || cost*next>900.) {
            healthy_=0;
            reason_="headroom";
            return rate_;
        }
        reason_="stable";
        if(++healthy_ >= (responsive ? 1u : limit_>30 ? 3u : 10u)) {
            rate_=next;
            healthy_=stable_=0;
            reason_="probe";
        }
        return rate_;
    }
};

inline bool expired_ai_input(std::uint64_t now, std::uint64_t stamp) {
    return stamp && now >= stamp && now - stamp > 90000000ULL;
}
}
