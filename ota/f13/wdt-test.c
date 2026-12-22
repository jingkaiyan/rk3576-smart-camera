/* Test fixture only. Never installed as a service. */
#include <linux/watchdog.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <err.h>
#include <string.h>
int main(int argc,char **argv) {
    struct watchdog_info info;
    int n=10, left;
    if(argc!=2||strcmp(argv[1],"--expire-spare-a"))return 2;
    sync();
    int fd=open("/dev/watchdog0",O_WRONLY|O_CLOEXEC);
    if(fd<0||ioctl(fd,WDIOC_GETSUPPORT,&info)||ioctl(fd,WDIOC_SETTIMEOUT,&n)||
       ioctl(fd,WDIOC_KEEPALIVE,0))err(1,"wdt");
    printf("watchdog=%s timeout=%d\n",info.identity,n); fflush(stdout);
    for(int i=0;i<60;i++) {
        if(!ioctl(fd,WDIOC_GETTIMELEFT,&left)) {printf("left=%d\n",left);fflush(stdout);}
        sleep(1);
    }
    errx(1,"watchdog did not reset board");
}
