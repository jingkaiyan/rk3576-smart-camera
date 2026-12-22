#include <srt/srt.h>
#include <arpa/inet.h>
#include <atomic>
#include <thread>
#include <vector>
#include <iostream>
#include <chrono>
#include <algorithm>
using namespace std::chrono_literals;
using Clock=std::chrono::steady_clock;
struct Stat{int video=0,audio=0,gaps=0,bytes=0;bool failed=false;};
int main(int argc,char** argv) {
 if(argc<4)return 2;
 int latency=argc>5?atoi(argv[5]):120;
 if(latency<20||latency>2000)return 2;
 std::string key; std::cin>>key;
 int n=atoi(argv[2]),sec=atoi(argv[3]);
 srt_startup(); srt_setloglevel(2);
 std::vector<Stat> stats(n);
 std::vector<std::thread> workers;
 std::atomic<int> connected{0};
 auto start=Clock::now()+std::chrono::seconds(4+n/6);
 auto end=start+std::chrono::seconds(sec);
 for(auto& stat:stats){
  workers.emplace_back([&stat,&key,&start,&end,&connected,argv,latency]{
    int fd=srt_create_socket(),k=16,t=2000,delay=latency;
    srt_setsockflag(fd,SRTO_PBKEYLEN,&k,4);srt_setsockflag(fd,SRTO_PASSPHRASE,key.data(),key.size());
    srt_setsockflag(fd,SRTO_RCVTIMEO,&t,4);srt_setsockflag(fd,SRTO_LATENCY,&delay,4);
    sockaddr_in peer{}; peer.sin_family=AF_INET;peer.sin_port=htons(18983);inet_pton(AF_INET,argv[1],&peer.sin_addr);
    if(srt_connect(fd,(sockaddr*)&peer,sizeof(peer))<0){stat.failed=true;srt_close(fd);return;}
    connected++;
    int last[8192];std::fill_n(last,8192,-1);
    unsigned char packet[2048];
    while(Clock::now()<end){
     int len=srt_recvmsg(fd,(char*)packet,sizeof(packet));
     if(len<=0||len%188){stat.failed=true;break;}
     if(Clock::now()<start)continue;
     stat.bytes+=len;
     for(int i=0;i<len;i+=188){
      auto p=packet+i;int pid=((p[1]&31)<<8)|p[2];
      if(p[0]!=71){stat.failed=true;break;}
      if(pid==8191||!(p[3]&16))continue;
      int cc=p[3]&15;
      if(last[pid]>=0&&((last[pid]+1)&15)!=cc){if(stat.gaps<12)std::cerr<<"ms="<<std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count()<<" pid="<<pid<<" last="<<last[pid]<<" cc="<<cc<<"\n";stat.gaps++;}
      last[pid]=cc;
      int j=4+((p[3]&32)?1+p[4]:0);
      if((p[1]&64)&&j+4<=188&&!p[j]&&!p[j+1]&&p[j+2]==1){
       if((p[j+3]&240)==224)stat.video++;
       if((p[j+3]&224)==192)stat.audio++;
      }
     }
    }
    srt_close(fd);
  });
  std::this_thread::sleep_for(70ms);
 }
 for(auto& w:workers)w.join();
 int min=100000,err=0,loss=0,bytes=0;
 for(auto& v:stats){min=std::min(min,v.video);err+=v.failed||!v.audio;loss+=v.gaps;bytes+=v.bytes;}
 std::cout<<"clients="<<n<<" connected="<<connected<<" bad="<<err<<" gaps="<<loss<<" min_fps="<<min/double(sec)<<" total_mbps="<<bytes*8.0/sec/1e6<<std::endl;
 srt_cleanup();
 int expected=argc>4?atoi(argv[4]):30;
 return err||loss||min<sec*(expected-1);
}
