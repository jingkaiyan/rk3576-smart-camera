#include "vision_policy.hpp"
#include "ai_frame_budget.hpp"
#include <cassert>

using namespace rkrobot;
int main(){
    SceneBudget s;
    std::uint64_t t=0;
    auto scene=[&](unsigned people,bool motion,double area){
        for(int i=0;i<20;i++){
            t+=50000000;
            s.observe(t,people,.5,.5,motion,area);
            s.observe(t,1,.1,.2,true,.8); // duplicate
        }
        return s.finish();
    };
    for(int i=0;i<5;++i) assert(scene(0,false,0)==30);
    assert(scene(0,false,0)==15);
    assert(scene(0,true,.02)==30);
    assert(scene(1,false,0)==40);
    for(int i=0;i<8;++i) s.observe(t+=50000000,1,.1+.05*i,.5,false,0);
    assert(s.finish()==60);
    for(int i=0;i<3;++i) assert(scene(0,false,0)==60);
    assert(scene(0,false,0)==30);
    assert(scene(0,true,.06)==60);
    assert(s.finish()==30);
    VisionAdmission gate;
    for(VisionLoad v: {VisionLoad{90},VisionLoad{-1,90},VisionLoad{-1,-1,9,98}}){
        assert(gate.update(v)==60);
        assert(gate.update(v)==30);
        assert(gate.update({80})==30);
        for(int i=0;i<3;++i) assert(gate.update({})==30);
        assert(gate.update({})==60);
    }
    assert(gate.update({-1,-1,3})==20);
    assert(gate.update({-1,-1,1})==15);
    assert(gate.update({-1,-1,5})==15);
    for(int i=0;i<4;++i)gate.update({});
    assert(gate.update({-1,-1,-1,-1,ResourcePressure::Critical})==15);
    AiFrameBudget b(60);
    auto run=[&](unsigned cap){return b.update(0,0,0,b.rate(),true,true,1,52,10,cap,true);};
    for(int i=0;i<10;++i){
        assert(run(15)==15);
        for(auto rate:{30u,40u,50u,60u})assert(run(60)==rate);
        assert(run(40)==40);
        assert(run(20)==20);
    }
    assert(b.ceiling()==60);
    for(int i=0;i<6;++i)run(60);
    assert(b.rate()==60);
    assert(b.update(0,0,0,60,true,false,1.,45,10,40,true)==30);
    assert(b.update(1,0,0,30,true,true,1.,45,10,15,true)==15);
}
