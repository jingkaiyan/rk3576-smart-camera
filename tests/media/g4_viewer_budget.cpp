#include "viewer_budget.hpp"
#include <cassert>
int main(){
    ViewerBudget v;
    unsigned state,rx,cap;
    for(auto x:{"","1a1","-1a2a3","1a1a2\r","1a0a3","3a1a2","1a100001a3"})
        assert(!v.parse(x,state,rx,cap));
    auto sample=[&](long long s,unsigned b,const char* m){
        return v.update(s*1000000,s*1000000,"one",m,b,1000000,8000000);
    };
    assert(sample(11,8000000,"1a4000a3500")==8000000);
    assert(sample(11,8000000,"1a4000a3500")==8000000);
    assert(sample(12,8000000,"1a4000a3500")==4000000);
    for(int i=13;i<=18;i++)assert(sample(i,4000000,"2a4000a50000")==4000000);
    for(int i=19;i<=21;i++)assert(sample(i,4000000,"0a4000a50000")==4000000);
    assert(sample(22,4000000,"0a4000a50000")==5000000);
    assert(sample(28,5000000,"")==6250000); // no jump back to 8 Mbps on loss of feedback
    assert(sample(29,6250000,"")==6250000);
    assert(sample(33,6250000,"")==7812500);
    assert(sample(38,7812500,"")==8000000);
    assert(v.update(39000000,39000000,"","1a1a1",3000000,1000000,8000000)==8000000);
    assert(sample(40,8000000,"1a1000a1200")==8000000);
    assert(sample(46,8000000,"1a1000a1200")==8000000); // old bad sample expired
    assert(sample(47,8000000,"1a1000a1200")==4000000);
    assert(v.update(48000000,49000000,"one","1a1000a1200",4000000,1000000,8000000)==4000000);
    assert(v.update(49000000,49000000,"other","1a1000a1200",4000000,1000000,8000000)==8000000);
}
