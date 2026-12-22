// Local-only viewer. Provision pins with k7-pair.sh, independent of the cloud account.
#include <openssl/ssl.h>
#include <signal.h>
#include <poll.h>
#include <sys/stat.h>
#include <memory>
#include <thread>
#include <atomic>
#include "k7_local.hpp"
#include "k7_mdns.hpp"

namespace {
std::atomic<int> pending{0};
std::string folder, server_id;
std::string fingerprint(X509* cert){
    unsigned char bytes[32];
    unsigned n=0;
    if(!cert || X509_digest(cert, EVP_sha256(),bytes,&n)!=1 || n!=32)return {};
    return local_watch::hex(bytes,n);
}
bool allowed(const std::string& id){
    std::string value;
    if(!local_watch::pin(id))return false;
    if(std::ifstream(folder+"/viewer")>>value)return value==id;
    long long until=0;
    return (std::ifstream(folder+"/account")>>value>>until) && value==id &&
        until>time(nullptr) && until<=time(nullptr)+86400;
}
int verify(int ok,X509_STORE_CTX* ctx){
    auto cert=X509_STORE_CTX_get_current_cert(ctx);
    if(!cert || X509_STORE_CTX_get_error_depth(ctx)!=0)return 0;
    const auto id=fingerprint(cert);
    if(!allowed(id))return 0;
    return ok || X509_STORE_CTX_get_error(ctx)==X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT;
}
void handle(SSL_CTX* ctx,int fd){
    timeval t{3,0};
    setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&t,sizeof t);
    setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&t,sizeof t);
    std::unique_ptr<SSL,decltype(&SSL_free)> peer(SSL_new(ctx),SSL_free);
    SSL* ssl=peer.get();
    if(!ssl || !SSL_set_fd(ssl,fd) || SSL_accept(ssl)!=1)return;
    std::unique_ptr<X509,decltype(&X509_free)> cert(SSL_get_peer_certificate(ssl),X509_free);
    auto id=fingerprint(cert.get());
    if(!allowed(id))return;
    std::string request;
    char buf[96];
    while(request.size()<96 && request.find('\n')==std::string::npos){
        int n=SSL_read(ssl,buf,sizeof buf);
        if(n<=0)return;
        request.append(buf,n);
    }
    std::string secret;
    if(!(std::ifstream("/data/device/p2p.key")>>secret))return;
    std::string response;
    if(request.rfind("1080 ",0)==0 || request.rfind("720 ",0)==0){
        auto metric=request.substr(request.find(' ')+1);
        if(metric.empty() || metric.back()!='\n')return;
        metric.pop_back();
        if(metric.find_first_not_of("0123456789a")!=std::string::npos)return;
        local_watch::issue("\r\nX-K7-Feedback: "+metric+"\r\n",secret,id,request[0]=='7'?"720":"2160",
            [&](int code,const std::string& body){
                response=std::to_string(code)+" "+body+"\n";
            });
    }else if(request=="check\n")response="200 {}\n";
    else return;
    SSL_write(ssl,response.data(),static_cast<int>(response.size()));
    SSL_shutdown(ssl);
}
bool nearby(in_addr addr){
    ifaddrs* entries=nullptr;
    if(getifaddrs(&entries)!=0)return false;
    bool match=false;
    for(auto p=entries;p;p=p->ifa_next){
        if(!p->ifa_addr || !p->ifa_netmask || p->ifa_addr->sa_family!=AF_INET ||
           (strcmp(p->ifa_name,"end0") && strcmp(p->ifa_name,"eth0")))continue;
        auto a=reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr.s_addr;
        auto m=reinterpret_cast<sockaddr_in*>(p->ifa_netmask)->sin_addr.s_addr;
        if(m && !((addr.s_addr^a)&m))match=true;
    }
    freeifaddrs(entries);
    return match;
}
int listener(int type,const char* address){
    int fd=socket(AF_INET,type|SOCK_CLOEXEC,0);
    sockaddr_in a{};
    a.sin_family=AF_INET;a.sin_port=htons(28879);
    int yes=1;
    if(fd<0 || setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes) ||
       inet_pton(AF_INET,address,&a.sin_addr)!=1 ||
       bind(fd,reinterpret_cast<sockaddr*>(&a),sizeof a))return -1;
    return fd;
}
}
int main(int argc,char** argv){
    if(argc!=2)return 2;
    signal(SIGPIPE,SIG_IGN);
    folder=argv[1];
    auto ctx=SSL_CTX_new(TLS_server_method());
    if(!ctx || !SSL_CTX_set_min_proto_version(ctx,TLS1_2_VERSION) ||
       SSL_CTX_use_certificate_file(ctx,(folder+"/lan.pem").c_str(),SSL_FILETYPE_PEM)!=1 ||
       SSL_CTX_use_PrivateKey_file(ctx,(folder+"/lan.key").c_str(),SSL_FILETYPE_PEM)!=1 ||
       SSL_CTX_check_private_key(ctx)!=1)return 2;
    SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,verify);
    SSL_CTX_set_options(ctx,SSL_OP_NO_TICKET);
    SSL_CTX_set_session_cache_mode(ctx,SSL_SESS_CACHE_OFF);
    server_id=fingerprint(SSL_CTX_get0_certificate(ctx));
    if(server_id.empty())return 2;
    auto ip=local_watch::lan();
    int tcp=listener(SOCK_STREAM,ip.c_str()),udp=listener(SOCK_DGRAM,"0.0.0.0");
    if(tcp<0 || udp<0 || listen(tcp,4))return 1;
    k7mdns::start(ip);
    pollfd fds[]={{tcp,POLLIN,0},{udp,POLLIN,0}};
    auto after=std::chrono::steady_clock::now();
    for(;;){
        if(poll(fds,2,3000)<0 && errno!=EINTR)return 1;
        if(ip!=local_watch::lan())return 1;
        sockaddr_in from{};
        socklen_t len=sizeof from;
        if(fds[1].revents&POLLIN){
            char query[80];
            auto now=std::chrono::steady_clock::now();
            int n=recvfrom(udp,query,sizeof query,0,reinterpret_cast<sockaddr*>(&from),&len);
            if(n==72 && !memcmp(query,"K7-LAN1 ",8) && now>=after && nearby(from.sin_addr)){
                after=now+std::chrono::milliseconds(100);
                std::string client(query+8,64);
                if(client.find_first_not_of("0123456789abcdef")!=std::string::npos)continue;
                std::string answer="K7-LAN1 "+server_id;
                sendto(udp,answer.data(),answer.size(),0,reinterpret_cast<sockaddr*>(&from),len);
            }
        }
        if(fds[0].revents&POLLIN){
            len=sizeof from;
            int fd=accept(tcp,reinterpret_cast<sockaddr*>(&from),&len);
            if(fd<0)continue;
            if(pending>=4 || !nearby(from.sin_addr)){close(fd);continue;}
            ++pending;
            std::thread([ctx,fd]{
                try{handle(ctx,fd);}catch(...){}
                close(fd);--pending;
            }).detach();
        }
    }
}
