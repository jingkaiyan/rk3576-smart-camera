// Tailnet Serve talks only to loopback. The camera initiates mTLS to the gateway.
#include <openssl/ssl.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <thread>
#include <atomic>
#include <string>
#include <memory>
#include "k7_local.hpp"
namespace {
SSL_CTX* ctx;
sockaddr_in remote{};
std::atomic<int> clients{0};
void forward(int fd){
    int out=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    timeval timeout{8,0};
    for(int s:{fd,out}){
        setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout));
        setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
    }
    char prefix[8192];
    if(recv(fd,prefix,15,MSG_PEEK|MSG_WAITALL)==15 &&
       (!memcmp(prefix,"GET /k7-local/",14) || !memcmp(prefix,"POST /k7-local/",15))){
        std::string request;
        while(request.size()<sizeof(prefix)){
            int n=recv(fd,prefix,sizeof(prefix),0);
            if(n<=0)break;
            request.append(prefix,n);
            auto end=request.find("\r\n\r\n");
            if(end!=std::string::npos){
                local_watch::serve(fd,request.substr(0,end+2));
                break;
            }
        }
        close(fd);close(out);--clients;
        return;
    }
    std::unique_ptr<SSL,decltype(&SSL_free)> tls(SSL_new(ctx),SSL_free);
    auto* ssl=tls.get();
    timeval dial{1,0};
    setsockopt(out,SOL_SOCKET,SO_SNDTIMEO,&dial,sizeof(dial));
    if(ssl && !connect(out,reinterpret_cast<sockaddr*>(&remote),sizeof(remote)) &&
       SSL_set_fd(ssl,out)==1 && SSL_set1_host(ssl,"k7-gateway")==1 && SSL_connect(ssl)==1){
        setsockopt(out,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
        pollfd fds[]={{fd,POLLIN,0},{out,POLLIN,0}};
        char buf[16384];
        while(poll(fds,2,SSL_pending(ssl)?0:60000)>0 || SSL_pending(ssl)){
            if(fds[0].revents&POLLIN){
                int n=read(fd,buf,sizeof(buf));
                if(n<=0 || SSL_write(ssl,buf,n)!=n)break;
            }
            if((fds[1].revents&POLLIN)||SSL_pending(ssl)){
                int n=SSL_read(ssl,buf,sizeof(buf)),offset=0;
                if(n<=0)break;
                while(offset<n){
                    int sent=write(fd,buf+offset,n-offset);
                    if(sent<=0)break;
                    offset+=sent;
                }
                if(offset<n)break;
            }
            if((fds[0].revents|fds[1].revents)&(POLLERR|POLLHUP|POLLNVAL))break;
        }
        SSL_shutdown(ssl);
    }
    close(fd); close(out); --clients;
}
}
int main(int argc,char** argv){
    signal(SIGPIPE,SIG_IGN);
    ctx=SSL_CTX_new(TLS_client_method());
    remote.sin_family=AF_INET;remote.sin_port=htons(38877);
    if(argc!=2 || inet_pton(AF_INET,argv[1],&remote.sin_addr)!=1 || !ctx ||
       SSL_CTX_load_verify_locations(ctx,"/data/device/gateway.pem",nullptr)!=1 ||
       SSL_CTX_use_certificate_file(ctx,"/data/device/camera.pem",SSL_FILETYPE_PEM)!=1 ||
       SSL_CTX_use_PrivateKey_file(ctx,"/data/device/camera.key",SSL_FILETYPE_PEM)!=1)return 2;
    SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER,nullptr);
    int sock=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0),yes=1;
    setsockopt(sock,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
    sockaddr_in local{};
    local.sin_family=AF_INET;local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);local.sin_port=htons(28878);
    if(bind(sock,reinterpret_cast<sockaddr*>(&local),sizeof(local))||listen(sock,16))return 1;
    for(;;){
        int fd=accept(sock,nullptr,nullptr);
        if(fd<0)return 1;
        if(clients>=16){close(fd);continue;}
        ++clients;
        std::thread(forward,fd).detach();
    }
}
