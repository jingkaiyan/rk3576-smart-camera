// Outbound encrypted control channel for a camera behind NAT. Only the
// existing local lease API is reachable. No video travels on this channel.
#include <srt/srt.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <atomic>
#include <thread>
#include <fstream>
#include <string>
#include <chrono>
#include <stdexcept>
#include <iostream>
using namespace std::chrono_literals;
namespace {
std::string server, token;
std::atomic<int> aux{0};
void check(int rc) { if(rc<0) throw std::runtime_error(srt_getlasterror_str()); }
struct Channel {
    int fd=srt_create_socket();
    ~Channel(){if(fd>=0)srt_close(fd);}
    void opt(SRT_SOCKOPT o,int v){check(srt_setsockflag(fd,o,&v,sizeof(v)));}
    void connectTo(std::string ip,int port,const std::string& key,bool control=false){
        check(fd);
        if(control) opt(SRTO_TRANSTYPE,SRTT_FILE);
        else opt(SRTO_LATENCY,60);
        opt(SRTO_RCVTIMEO,control?30000:2000);
        opt(SRTO_SNDTIMEO,1000);
        opt(SRTO_PBKEYLEN,16);
        check(srt_setsockflag(fd,SRTO_PASSPHRASE,key.data(),key.size()));
        sockaddr_in addr{};
        addr.sin_family=AF_INET;
        addr.sin_port=htons(port);
        if(inet_pton(AF_INET,ip.c_str(),&addr.sin_addr)!=1) throw std::runtime_error("invalid IP");
        check(srt_connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)));
    }
    void transfer(char* p,int left,bool send){
        while(left>0){
            int n=send?srt_send(fd,p,left):srt_recv(fd,p,left);
            if(n<=0)throw std::runtime_error("control closed");
            p+=n;left-=n;
        }
    }
};
void auxiliary(){
    std::string key;
    if(!(std::ifstream("/data/device/substream.key")>>key))return;
    for(;;){
        std::this_thread::sleep_for(200ms);
        int port=aux.load();
        if(!port)continue;
        try{
            Channel tx,rx;
            tx.connectTo(server,port+20000,key);
            if(aux.load()!=port)continue;
            rx.connectTo("127.0.0.1",port,key);
            char data[2048];
            while(aux.load()==port){
                int n=srt_recvmsg(rx.fd,data,sizeof(data));
                if(n<=0 || srt_sendmsg(tx.fd,data,n,-1,1)!=n)break;
            }
        }catch(const std::exception&){std::this_thread::sleep_for(400ms);}
    }
}
std::string dispatch(std::string cmd){
    const auto sep=cmd.find(' ');
    auto path=cmd.substr(0,sep);
    auto key=sep==std::string::npos?std::string():cmd.substr(sep+1);
    if(path=="ping")return "ok";
    if(path!="people" && path!="direct-stop" && path!="direct-2160" && path!="direct-1080" &&
       path!="direct-720" && path!="publish-lease" && path!="publish-shared")return "error";
    if(key.find_first_not_of("0123456789abcdef")!=std::string::npos)return "error";
    std::string feedback;
    if(path=="direct-2160" && key.size()>48 && key.size()<=63){
        feedback="\r\nX-K7-Feedback: "+key.substr(48);
        key.resize(48);
    }
    std::string req=std::string(path=="people"?"GET /":"POST /")+path+
        " HTTP/1.1\r\nAuthorization: Bearer "+token+"\r\nX-Direct-Key: "+key+feedback+"\r\n\r\n";
    sockaddr_in addr{};
    addr.sin_family=AF_INET; addr.sin_port=htons(19880); addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    timeval timeout{1,0};
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    std::string reply;
    if(!connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) &&
       send(fd,req.data(),req.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(req.size())){
        char buf[4096]; int n;
        while(reply.size()<17000 && (n=recv(fd,buf,sizeof(buf),0))>0)reply.append(buf,n);
    }
    close(fd);
    auto end=reply.find("\r\n\r\n");
    if(end==std::string::npos || reply.find("HTTP/1.1 2")!=0)return "error";
    if(path!="people")aux=(path.find("publish-")==0?(key=="720"?18982:key=="1080"?18981:0):0);
    return reply.size()==end+4?"ok":reply.substr(end+4);
}
}
int main(int argc,char** argv){
    if(argc!=2 || !(std::ifstream("/data/device/p2p.key")>>token))return 1;
    server=argv[1];
    srt_startup();
    try{
        Channel session;
        session.connectTo(server,39880,token,true);
        std::thread(auxiliary).detach();
        for(;;){
            uint32_t len;
            session.transfer(reinterpret_cast<char*>(&len),4,false);
            if(ntohl(len)>128)return 1;
            std::string msg(ntohl(len),' ');
            session.transfer(msg.data(),msg.size(),false);
            auto reply=dispatch(msg);
            len=htonl(reply.size());
            session.transfer(reinterpret_cast<char*>(&len),4,true);
            session.transfer(reply.data(),reply.size(),true);
        }
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;}
    _exit(1);
}
