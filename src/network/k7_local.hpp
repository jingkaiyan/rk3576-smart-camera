#include <functional>
#pragma once
#include "k7_lan.hpp"
#include <unistd.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <ctime>
#include <fstream>
#include <mutex>
#include <cstring>
#include <chrono>

namespace local_watch {
inline std::string hex(const unsigned char* bytes,size_t n){
    const char* digits="0123456789abcdef";
    std::string s;
    for(size_t i=0;i<n;++i){ s+=digits[bytes[i]>>4];s+=digits[bytes[i]&15]; }
    return s;
}
inline bool valid(const std::string& grant,const std::string& secret,long long now){
    if(secret.empty() || grant.size()!=108 || grant[10]!='.' || grant[43]!='.' ||
       grant.find_first_not_of("0123456789")!=10)return false;
    auto expiry=std::stoll(grant.substr(0,10));
    if(expiry<=now || expiry>now+1800)return false;
    auto msg="k7-local-v1:"+grant.substr(0,43);
    unsigned char digest[32];
    if(!HMAC(EVP_sha256(),secret.data(),static_cast<int>(secret.size()),
        reinterpret_cast<const unsigned char*>(msg.data()),msg.size(),digest,nullptr))return false;
    return CRYPTO_memcmp(hex(digest,32).data(),grant.data()+44,64)==0;
}
inline void reply(int fd,int code,const std::string& data="{}"){
    std::string msg="HTTP/1.1 "+std::to_string(code)+" Result\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: application/json\r\nContent-Length: "+std::to_string(data.size())+"\r\n\r\n"+data;
    send(fd,msg.data(),msg.size(),MSG_NOSIGNAL);
}
// Reconstruct a fixed loopback request. Never pass arbitrary client headers to control.
inline bool lease(const std::string& token,const std::string& profile,const std::string& key,const std::string& metric){
    int sock=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    if(sock<0)return false;
    sockaddr_in addr{};
    addr.sin_family=AF_INET;addr.sin_port=htons(19880);addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    timeval timeout{1,0};
    setsockopt(sock,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
    std::string req="POST /direct-"+profile+" HTTP/1.1\r\nAuthorization: Bearer "+token+
        "\r\nX-Offline: 1\r\nX-Direct-Key: "+key+"\r\nX-K7-Feedback: "+metric+"\r\n\r\n";
    std::string resp;
    if(connect(sock,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0 &&
       send(sock,req.data(),req.size(),MSG_NOSIGNAL)==static_cast<ssize_t>(req.size())){
        char buf[1024];int n;
        while(resp.size()<4096 && (n=recv(sock,buf,sizeof(buf),0))>0)resp.append(buf,n);
    }
    close(sock);
    return resp.find("HTTP/1.1 200")==0 && resp.find("\"ready\":true")!=std::string::npos;
}
using Reply=std::function<void(int,const std::string&)>;
inline void issue(const std::string& request,const std::string& secret,
                  const std::string& grant,const std::string& height,Reply answer){
    auto reply=[&](int code,const std::string& body="{}"){answer(code,body);};
    const auto ip=lan();
    if(ip.empty())return reply(503);
    static std::mutex guard;
    static std::string key,profile,owner;
    static std::chrono::steady_clock::time_point until;
    std::unique_lock<std::mutex> lock(guard,std::try_to_lock);
    if(!lock)return reply(423);
    auto now=std::chrono::steady_clock::now();
    if(now<until && owner!=grant)return reply(423);
    if(now>=until || profile!=height){
        unsigned char random[24];
        if(RAND_bytes(random,sizeof random)!=1)return reply(503);
        key=hex(random,sizeof random);
        // Accept proof of an existing direct key. Never accept a peer-selected new key.
        long long expiry;
        std::string running,current;
        if(std::ifstream("/run/rk3576-srt/direct")>>expiry>>current>>running &&
           current==height && running.size()==48 &&
           expiry>std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count()){
            unsigned char digest[32];
            if(EVP_Digest(running.data(),running.size(),digest,nullptr,EVP_sha256(),nullptr)==1 &&
               request.find("\r\nX-K7-Resume: "+hex(digest,32)+"\r\n")!=std::string::npos)
                key=running;
        }
        profile=height;owner=grant;
    }
    std::string metric;
    const std::string field="\r\nX-K7-Feedback: ";
    auto pos=request.find(field);
    if(pos!=std::string::npos){
        pos+=field.size();
        metric=request.substr(pos,request.find("\r\n",pos)-pos);
        if(metric.size()>15 || metric.find_first_not_of("0123456789a")!=std::string::npos)metric.clear();
    }
    until=now+std::chrono::seconds(12);
    for(int i=0;i<20;++i){
        if(lease(secret,profile,key,metric)){
            std::string spec=height=="720"?"720,\"target_fps\":30":"1080,\"target_fps\":60";
            return reply(200,"{\"id\":\"local\",\"route\":\"direct\",\"port\":18983,\"host\":\""+ip+
                "\",\"height\":"+spec+",\"key\":\""+key+"\"}");
        }
        usleep(150000);
    }
    reply(503);
}
inline bool pin(const std::string& id){
    return id.size()==64 && id.find_first_not_of("0123456789abcdef")==std::string::npos;
}
// Opt-in per-device provisioning. A grant cannot replace an existing operator binding.
inline void bind_viewer(int fd,const std::string& request){
    const char* provision=getenv("K7_LAN_BIND");
    if(!provision || *provision!='/')return reply(fd,403);
    const std::string field="\r\nX-K7-Phone: ";
    auto offset=request.find(field);
    if(offset==std::string::npos)return reply(fd,400);
    offset+=field.size();
    auto client=request.substr(offset,request.find("\r\n",offset)-offset);
    if(!pin(client))return reply(fd,400);
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    std::string dir(provision),server,existing;
    if(!(std::ifstream(dir+"/board.pin")>>server) || !pin(server))return reply(fd,503);
    if(std::ifstream(dir+"/viewer")>>existing && existing!=client)return reply(fd,423);
    long long expiry=0;
    if(std::ifstream(dir+"/account")>>existing>>expiry && existing!=client && expiry>time(nullptr))
        return reply(fd,423);
    std::ofstream out(dir+"/account.new");
    out<<client<<' '<<time(nullptr)+86400<<'\n';
    out.close();
    if(!out || rename((dir+"/account.new").c_str(),(dir+"/account").c_str()))return reply(fd,503);
    reply(fd,200,"{\"board\":\""+server+"\"}");
}
inline void serve(int fd,const std::string& request){
    auto start=request.find("\r\nAuthorization: Bearer ");
    std::string secret;
    if(start==std::string::npos || !(std::ifstream("/data/device/p2p.key")>>secret))return reply(fd,401);
    start+=strlen("\r\nAuthorization: Bearer ");
    auto grant=request.substr(start,request.find("\r\n",start)-start);
    if(!valid(grant,secret,time(nullptr)))return reply(fd,401);
    const auto line=request.substr(0,request.find("\r\n"));
    if(line=="POST /k7-local/bind HTTP/1.1")return bind_viewer(fd,request);
    std::string height;
    if(line=="GET /k7-local/720 HTTP/1.1")height="720";
    else if(line=="GET /k7-local/1080 HTTP/1.1")height="2160";
    else return reply(fd,404);
    issue(request,secret,grant,height,[&](int code,const std::string& body){
        reply(fd,code,body);
    });
}
}
