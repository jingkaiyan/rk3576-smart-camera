// K7-only impairment fixture. No external listener, payload logging or decoding.
#include <arpa/inet.h>
#include <stdio.h>
#include <unistd.h>
int main(void) {
    int s=socket(AF_INET,SOCK_DGRAM,0);
    struct sockaddr_in src={.sin_family=AF_INET,.sin_port=htons(18983),
        .sin_addr.s_addr=htonl(INADDR_LOOPBACK)}, peer={0}, server=src;
    server.sin_port=htons(18982);
    if(s<0 || bind(s,(void*)&src,sizeof src)) return 1;
    alarm(40);
    unsigned packets=0;
    for(;;){
        unsigned char buf[65536];
        socklen_t len=sizeof src;
        ssize_t n=recvfrom(s,buf,sizeof buf,0,(void*)&src,&len);
        if(n<0) return 2;
        if(src.sin_addr.s_addr!=server.sin_addr.s_addr) continue;
        if(src.sin_port==server.sin_port){
            if(!peer.sin_port) continue;
            if(n>1000 && ++packets%80==0){
                fprintf(stderr,"drop=%u\n",packets);
                continue;
            }
        }else{
            if(peer.sin_port && src.sin_port!=peer.sin_port)continue;
            peer=src;
        }
        if(sendto(s,buf,n,0,(void*)(src.sin_port==server.sin_port?&peer:&server),len)!=n)
            return 3;
    }
}
