#pragma once
#include <algorithm>
#include <sstream>
#include <string>

struct ViewerBudget {
    unsigned bad=0,good=0;
    long long last=0,changed=0;
    std::string owner;
    static bool parse(const std::string& value,unsigned& state,unsigned& received,unsigned& capacity){
        if(value.empty() || value.size()>15 || value.find_first_not_of("0123456789a")!=std::string::npos)return false;
        std::istringstream in(value);
        char a,b;
        return (in>>state>>a>>received>>b>>capacity) && in.eof() && a=='a' && b=='a'
            && state<=2 && received>0 && received<=100000 && capacity<=100000;
    }
    unsigned update(long long now,long long stamp,const std::string& epoch,const std::string& report,
                    unsigned current,unsigned floor,unsigned ceiling){
        if(owner!=epoch){*this={};owner=epoch;current=ceiling;}
        unsigned state,rx,cap;
        // Outside a sole live viewer, always restore the fixed shared profile.
        if(epoch.empty()) return ceiling;
        const bool usable=stamp>0 && stamp<=now && now-stamp<=4500000 &&
                          parse(report,state,rx,cap);
        if(!usable){
            bad=good=0;
            // Missing receiver telemetry is not proof of a recovered network.
            // Hold the last rate for 5s, then probe at most one step per 5s.
            if(!last) return ceiling;
            if(now-last>5000000 && now-changed>=5000000 && current<ceiling){
                changed=now;
                return std::min(ceiling,current+std::max(500000u,current/4));
            }
            return current;
        }
        if(stamp<=last)return current;
        // A new valid report after a quiet window is not consecutive with
        // the old streak, even when no update() was called during the gap.
        if(last && stamp-last>4500000)bad=good=0;
        last=stamp;
        if(state==1){
            good=0;
            if(++bad>=2 && now-changed>=3000000){
                changed=now;bad=0;
                const unsigned measured=(cap?std::min(cap,rx):rx)*850;
                return std::max(floor,std::clamp(measured,current/2,current*85/100));
            }
        }else{
            bad=0;
            if(state==2)good=0; // Decoder or renderer pressure is not a bandwidth estimate.
            else if(++good>=4 && now-changed>=5000000 && current<ceiling){
                changed=now;good=0;
                return std::min(ceiling,current+std::max(500000u,current/4));
            }
        }
        return current;
    }
};
