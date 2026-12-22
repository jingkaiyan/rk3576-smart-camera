// Verify that a stale 4K viewer cannot interrupt 1080p capture.
// Run only on the K7 FHD profile, compare capture PID and counters before/after.
#include <stdint.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
int main(void) {
    const struct sockaddr_un addr={.sun_family=AF_UNIX,.sun_path="/run/rk3576-monitor/camera.sock"};
    uint32_t hello[16]={0x524b444d,2,1,0,0,3840,2160,0,0,60};
    alarm(4);
    int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0);
    if(fd<0||connect(fd,(const struct sockaddr*)&addr,sizeof(addr)))return 2;
    if(send(fd,hello,sizeof hello,MSG_NOSIGNAL)!=sizeof hello)return 3;
    char byte;
    ssize_t n=recv(fd,&byte,1,0);
    if(n>0||(n<0&&errno!=ECONNRESET))return 4;
    close(fd);
    puts("incompatible Hello rejected");
    return 0;
}
