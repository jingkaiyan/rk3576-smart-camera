#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <linux/fs.h>
#include <fcntl.h>
#include <err.h>
#include <endian.h>

static uint32_t get_unaligned_le32(const unsigned char *p)
{
    uint32_t n; memcpy(&n,p,4); return le32toh(n);
}
static void put_unaligned_le32(uint32_t n,unsigned char *p)
{
    n=htole32(n); memcpy(p,&n,4);
}
static uint32_t crc32(uint32_t c,const unsigned char *p,int n)
{
    c=~c;
    while(n--) {
        c^=*p++;
        for(int j=0;j<8;j++) c=(c>>1)^((0U-(c&1))&0xedb88320U);
    }
    return ~c;
}
#include "state.h"

#ifndef HOST_TEST
#include <sys/wait.h>
#include <time.h>

static void deadline(time_t limit)
{
    struct timespec now;
    if (clock_gettime(CLOCK_BOOTTIME, &now) || now.tv_sec >= limit)
        errx(1, "outside confirmation window");
}

static void business_gate(void)
{
    deadline(83);
    pid_t pid = fork();
    if (pid < 0) err(1, "fork");
    if (!pid) {
        char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", NULL};
        close(9);
        alarm(23);
        execle("/usr/sbin/k7-health", "k7-health", (char *)NULL, env);
        _exit(127);
    }
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status))
        errx(1, "local health failed");
    deadline(108);
}

static void same(const char *a,const char *b,int root)
{
    struct stat x,y;
    if(stat(a,&x)||stat(b,&y)||!S_ISBLK(x.st_mode)||
       (!root&&!S_ISBLK(y.st_mode))||x.st_rdev!=(root?y.st_dev:y.st_rdev))
        errx(1,"wrong device %s",a);
}
static unsigned param(const char *key)
{
    char buf[4096],*s;
    FILE *f=fopen("/proc/cmdline","r");
    if(!f||!fgets(buf,sizeof(buf),f)) errx(1,"cmdline");
    fclose(f);
    s=strstr(buf,key);
    if(!s) errx(1,"F13 loader required");
    return strtoul(s+strlen(key),NULL,10);
}
static const char *names[]={"linear-a","linear-b","hdr2-a","hdr2-b"};
int main(int argc,char **argv)
{
    unsigned char raw[1024],out[512],check[512],*p;
    int fd,lock,i,active=-1,tries=0,candidate=K7_NONE;
    const int parts[]={3,10,12,13};
    char path[4096],disk[80];
    unsigned long long size;
    const char *op=argc==2?argv[1]:"";
    lock=open("/run/k7-system-slot.lock",O_RDWR|O_CREAT|O_NOFOLLOW,0600);
    if(getenv("K7_LOCK_HELD")) {
        struct stat fd9, original;
        if(fstat(9,&fd9)||fstat(lock,&original)||fd9.st_dev!=original.st_dev||
           fd9.st_ino!=original.st_ino) errx(1,"invalid lock descriptor");
        close(lock);
        lock=9;
    }
    if(lock<0||flock(lock,LOCK_EX|LOCK_NB)) err(1,"slot lock");
    if(!realpath("/dev/k7-system",path)||strlen(path)>=sizeof(disk)) errx(1,"disk");
    strcpy(disk,path);
    snprintf(path,sizeof(path),"%sp11",disk);
    same(path,"/dev/k7-control",0);
    same(path,"/dev/disk/by-partlabel/k7ctrl",0);
    for(i=0;i<4;i++) {
        struct stat a,b;
        snprintf(path,sizeof(path),"%sp%d",disk,parts[i]);
        if(!stat(path,&a)&&!stat("/dev/k7-boot",&b)&&a.st_rdev==b.st_rdev) active=i;
    }
    if(active<0) errx(1,"unknown FIT");
    snprintf(path,sizeof(path),"%sp%d",disk,6+(active&1));
    same(path,"/",1);
    fd=open("/dev/k7-control",O_RDWR|O_SYNC|O_CLOEXEC);
    if(fd<0||ioctl(fd,BLKGETSIZE64,&size)||size!=4194304) errx(1,"control");
    for(i=0;i<2;i++)
        if(pread(fd,raw+512*i,512,i*65536)!=512) err(1,"read");
    i=newest(raw);
    if(i<0) errx(1,"no trustworthy state");
    p=raw+i*512;
    int base=stable(p),trial=pending(p);
    unsigned int seq=generation(p),boot=param(" k7.ab="),running=param(" k7.trial=");
    printf("active=%s confirmed=%s trial=%s left=%u generation=%u boot=%u trial_boot=%u valid=%d%d\n",
           names[active],names[base],trial?names[p[6]]:"-",p[7],seq,boot,running,valid(raw),valid(raw+512));
    if(!strcmp(op,"status")) return 0;
    if(!strcmp(op,"expired")) return (!trial&&active==base&&seq>boot) ? 2 : 0;
    if(!strcmp(op,"stage")) {
        if(trial||running||active!=base||seq!=boot||seq>0xfffffff8U) errx(1,"unsafe stage");
        candidate=base^1; tries=K7_MAX;
    } else if(!strcmp(op,"confirm")||!strcmp(op,"reject")) {
        if(!running||!trial||active!=p[6]||boot!=seq||p[7]>=K7_MAX) errx(1,"stale trial");
        if(!strcmp(op,"confirm")) { business_gate(); base=active; }
    } else errx(1,"status | stage | confirm | reject | expired");
    if(encode_state(out,p,base,candidate,tries)) errx(1,"state");
    off_t offset=(1-i)*65536;
    if(pwrite(fd,out,512,offset)!=512||fsync(fd)||ioctl(fd,BLKFLSBUF)||
       pread(fd,check,512,offset)!=512||memcmp(out,check,512)) errx(1,"commit verification failed");
    printf("%s verified generation=%u\n",op,generation(out));
    return 0;
}
#endif
