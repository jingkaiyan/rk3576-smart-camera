#include <ctime>
#include "rkcam_trace.hpp"
#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <map>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <tuple>
#include <vector>

namespace {
using namespace rkcam;
constexpr unsigned capacity=32768;
struct Record {
    uint64_t seen=0, lost=0, invalid=0, trigger=0;
    std::vector<Event> ring=std::vector<Event>(capacity);
    void add(const Event& e) {
        if (!e.ns || e.stage<Capture || e.stage>DmaObject ||
            (e.stage!=Unmatched && (!e.generation || !e.token || e.slot>=12))) {
            ++invalid;
            return;
        }
        ring[seen++ % capacity]=e;
        lost+=e.lost;
        if (!trigger && ((e.stage==Capture && e.value) || e.stage==Skip))
            trigger=seen;
    }
    void save(FILE* f) const {
        fprintf(f,"RKTRACE1 %lu %lu %lu %lu\n",seen,lost,invalid,trigger);
        for(auto i=seen>capacity ? seen-capacity : 0; i<seen; ++i){
            auto& e=ring[i%capacity];
            fprintf(f,"%lu %lu %lu %lu %lu %u %u %u %u\n",e.ns,e.generation,
                    e.token,e.value,e.lost,e.sequence,e.slot,e.peer,e.stage);
        }
        if(ferror(f) || fflush(f)) throw std::runtime_error("trace write failed");
    }
    void load(const char* path) {
        std::ifstream in(path);
        std::string magic;
        if(!(in>>magic>>seen>>lost>>invalid>>trigger) || magic!="RKTRACE1" || trigger>seen)
            throw std::runtime_error("bad trace header");
        for(auto i=seen>capacity ? seen-capacity : 0; i<seen; ++i){
            auto& e=ring[i%capacity];
            if(!(in>>e.ns>>e.generation>>e.token>>e.value>>e.lost>>e.sequence
                 >>e.slot>>e.peer>>e.stage) || !e.ns || e.stage<Capture || e.stage>DmaObject ||
               (e.stage!=Unmatched && (!e.generation || !e.token || e.slot>=12)))
                throw std::runtime_error("invalid or truncated event");
        }
        if(in>>magic) throw std::runtime_error("trailing data");
    }
    void report() const {
        using Key=std::tuple<uint64_t,uint64_t,unsigned,unsigned,unsigned>;
        std::map<Key,const Event*> start;
        std::map<Key,std::array<const Event*,AckSend+1>> peers;
        uint64_t gap=0,skip=0,unknown=0,duplicate=0,reverse=0,incomplete=0;
        std::vector<uint64_t> ipc,hold,queue,encoder,total,rga,infer,display,retire,ack;
        auto put=[&](const Event*& p,const Event& e){
            if(p){ ++duplicate; return; }
            p=&e;
        };
        for(auto i=seen>capacity ? seen-capacity : 0; i<seen; ++i){
            auto& e=ring[i%capacity];
            Key k{e.generation,e.token,e.sequence,e.slot,0};
            if(e.stage==Capture){ put(start[k],e); gap+=e.value; }
            else if(e.stage==DmaObject) continue;
            else if(e.stage==Skip) ++skip;
            else if(e.stage==Unmatched) ++unknown;
            else {
                std::get<4>(k)=e.peer;
                put(peers[k][e.stage],e);
            }
        }
        auto sample=[&](auto& list,const Event* a,const Event* b){
            if(!b) return;
            if(!a) ++incomplete;
            else if(b->ns<a->ns) ++reverse;
            else list.push_back(b->ns-a->ns);
        };
        for(auto& entry:peers){
            auto k=entry.first;
            std::get<4>(k)=0;
            auto c=start[k];
            auto& p=entry.second;
            sample(ipc,c,p[Receive]);
            if(p[AckSend]) sample(ack,p[AckSend],p[Release]);
            sample(rga,p[RgaStart],p[RgaDone]);
            sample(infer,p[InferStart],p[InferDone]);
            sample(display,p[Display],p[DisplayDone]);
            if(p[RgaDone]) sample(retire,p[RgaDone],p[Release]);
            sample(hold,c,p[Release]);
            sample(queue,p[Receive],p[Input]);
            if(p[Input] && p[Output] && p[Input]->value!=p[Output]->value) ++unknown;
            else {
                sample(encoder,p[Input],p[Output]);
                sample(total,c,p[Output]);
            }
        }
        std::cout<<"{\"seen\":"<<seen<<",\"overwritten\":"<<(seen>capacity?seen-capacity:0)
                 <<",\"sender_loss_lower_bound\":"<<lost<<",\"invalid\":"<<invalid
                 <<",\"trigger_event\":"<<trigger<<",\"sequence_missing\":"<<gap
                 <<",\"credit_skips\":"<<skip<<",\"unmatched\":"<<unknown
                 <<",\"duplicates\":"<<duplicate<<",\"reverse\":"<<reverse
                 <<",\"missing_start\":"<<incomplete;
        auto dist=[](const char* name,auto& v){
            std::sort(v.begin(),v.end());
            std::cout<<",\""<<name<<"\":{\"n\":"<<v.size();
            if(!v.empty()) std::cout<<",\"p50_us\":"<<v[(v.size()-1)/2]/1000.
                <<",\"p99_us\":"<<v[(v.size()*99-1)/100]/1000.;
            std::cout<<"}";
        };
        dist("owner_rx",ipc);
        dist("owner_ack",hold);
        dist("rx_input",queue);
        dist("input_au",encoder);
        dist("owner_au",total);
        dist("rga_sync",rga);
        dist("infer",infer);
        dist("display_ref",display);
        dist("rga_to_ack",retire);
        dist("ack_roundtrip",ack);
        std::cout<<"}\n";
    }
};
struct Socket {
    int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
    const char* path=nullptr;
    ~Socket(){ if(fd>=0) close(fd); if(path) unlink(path); }
};
void capture(Record& rec,const char* path,int seconds){
    Socket s;
    sockaddr_un addr{};
    addr.sun_family=AF_UNIX;
    if(*path!='/' || strlen(path)>=sizeof(addr.sun_path))
        throw std::runtime_error("invalid socket path");
    strcpy(addr.sun_path,path);
    if(bind(s.fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)))
        throw std::runtime_error("cannot bind private socket");
    s.path=path;
    auto deadline=now()+uint64_t(seconds)*1000000000;
    auto begin=now();
    auto cpu=std::clock();
    while(now()<deadline){
        pollfd p{s.fd,POLLIN,0};
        if(poll(&p,1,10)<0 && errno!=EINTR) throw std::runtime_error("poll failed");
        if(!(p.revents&POLLIN)) continue;
        Event e{};
        auto n=recv(s.fd,&e,sizeof(e),MSG_TRUNC);
        if(n!=sizeof(e)){ ++rec.invalid; continue; }
        rec.add(e);
        if(rec.trigger){
            if(rec.seen>=rec.trigger+256) break;
            deadline=std::min(deadline,now()+500000000);
        }
    }
    std::cerr<<"collector_cpu_ms="<<1000.*(std::clock()-cpu)/CLOCKS_PER_SEC
             <<" elapsed_ms="<<(now()-begin)/1e6<<"\n";
}
}
int main(int argc,char** argv){
    try {
        umask(0077);
        Record rec;
        const char* path="/run/rkcam-trace.sock";
        const char* out="frames.rkt";
        int seconds=30;
        if(argc==3 && std::string(argv[1])=="--replay") rec.load(argv[2]);
        else {
            for(int i=1;i<argc;i+=2){
                std::string arg=argv[i];
                if(i+1==argc) throw std::runtime_error("missing option value");
                if(arg=="--socket") path=argv[i+1];
                else if(arg=="--output") out=argv[i+1];
                else if(arg=="--duration") seconds=std::stoi(argv[i+1]);
                else throw std::runtime_error("unknown option");
            }
            if(seconds<1 || seconds>3600) throw std::runtime_error("duration 1..3600");
            auto* f=fopen(out,"wx");
            if(!f) throw std::runtime_error("need new output path");
            capture(rec,path,seconds);
            rec.save(f);
            if(fclose(f)) throw std::runtime_error("close failed");
        }
        rec.report();
        return rec.seen ? 0 : 3;
    } catch(const std::exception& e){ std::cerr<<e.what()<<"\n"; return 2; }
}
