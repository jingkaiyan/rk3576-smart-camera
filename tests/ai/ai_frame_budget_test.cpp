#include "ai_frame_budget.hpp"
#include <cassert>
#include "ai_overlay_time.hpp"

int main()
{
    using namespace rkrobot;
    assert(!expired_ai_input(91000000,1000000));
    assert(expired_ai_input(91000001,1000000));
    assert(!expired_ai_input(1,1000000));
    assert(!expired_ai_input(100000000,0));
    assert(overlay_step60(0,42)==0);
    assert(overlay_step60(100000000,100000000)==0);
    assert(overlay_step60(100000000,116666667)==1);
    assert(overlay_step60(100000000,133333333)==2);
    assert(overlay_step60(100000000,150000000)==3);
    assert(overlay_step60(100000000,220000001)==-1);
    assert(overlay_step60(100000000,1)==-1);
    EncoderWindow video;
    constexpr std::uint64_t sec=1000000000ULL;
    assert(!video.observe(sec,sec,60,60,59));
    assert(video.observe(2*sec,2*sec,120,120,119));
    assert(!video.observe(4*sec,2*sec,120,120,119));
    assert(!video.observe(5*sec,5*sec,180,180,179));
    assert(!video.observe(6*sec,6*sec,240,240,230));
    assert(!video.observe(7*sec,7*sec,5,5,4));
    assert(video.observe(8*sec,8*sec,65,65,64));
    AiObservations samples;
    for(unsigned i=1;i<=100;++i) samples.record(i,2.,18.);
    assert(samples.percentile(95)==95 && samples.cost()==9.);
    AiFrameBudget retry(60);
    auto good=[&](){return retry.update(0,0,0,retry.rate(),true,true,1.,48,10.);};
    for(int i=0;i<12;i++) good();
    assert(retry.rate()==60);
    for(int n=0;n<6;n++) {
        assert(retry.update(0,0,0,54,true)==60);
        assert(retry.update(0,0,0,54,true)==50);
        assert(retry.ceiling()==60 && retry.cooldown()<=24);
        for(unsigned i=0;i<27 && retry.rate()<60;i++) good();
        assert(retry.rate()==60);
    }
    assert(retry.update(1,0,0,60,true)==30);
    for(int i=0;i<40;i++)good();
    assert(retry.rate()==60);
    assert(retry.update(0,0,0,60,true,false)==30);
    for(int i=0;i<50;++i)retry.update(0,0,0,30,true,true,1.,81,10.);
    assert(retry.rate()==30);
    for(int i=0;i<30;++i)retry.update(0,0,0,retry.rate(),true,true,1.,50,17.);
    assert(retry.rate()==50);
    for(int i=0;i<4;i++)good();
    assert(retry.rate()==60);
    assert(retry.update(0,0,0,60,true,true,1.,105,9.)==60);
    assert(retry.update(0,0,0,60,true,true,1.,105,9.)==50);
    assert(retry.update(0,2,0,50,true)==40);
    for(int i=0;i<40;i++)good();
    assert(retry.rate()==60);
    AiFrameBudget shared(20);
    for(int i=0;i<20;i++) shared.update(0,0,0,20,true);
    assert(shared.rate()==20);
    AiFrameBudget b;
    assert(b.rate()==30);
    assert(b.update(1,0,0,30,true)==30);
    assert(b.update(3,0,0,30,true)==24);
    assert(b.update(0,2,0,24,true)==20);
    assert(b.update(0,0,3,20,true)==20);
    for(int i=0;i<9;i++) assert(b.update(0,0,0,20,true)==20);
    assert(b.update(0,0,0,20,false)==20);
    for(int i=0;i<9;i++) assert(b.update(0,0,0,20,true)==20);
    assert(b.update(0,0,0,12,true)==20);
    for(int i=0;i<10;i++) b.update(0,0,0,20,true);
    assert(b.rate()==24);
    for(int i=0;i<10;i++) b.update(0,0,0,24,true);
    assert(b.rate()==30);
}
