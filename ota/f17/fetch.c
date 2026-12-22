#define _GNU_SOURCE
#include <curl/curl.h>
#include <openssl/sha.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <err.h>

#define BLOCK 4194304L
#define RESERVE (24ULL<<20)
#define PACKAGE "candidate.raucb"
#define URL "https://10.16.48.202:38878/v1/bundle/"
static unsigned char data[BLOCK];
static size_t used,limit;
static size_t receive(char *src,size_t size,size_t n,void *arg){
    (void)arg;
    size_t bytes=size*n;
    if(bytes>limit-used)return 0;
    memcpy(data+used,src,bytes);
    used+=bytes;
    return bytes;
}
static int matches(const char *expected){
    unsigned char digest[32];
    char hex[65];
    if(!SHA256(data,limit,digest))errx(1,"sha256 failed");
    for(int i=0;i<32;i++)sprintf(hex+i*2,"%02x",digest[i]);
    return !strcmp(expected,hex);
}
static int header(CURL *c,const char *name,const char *expected){
    struct curl_header *h=NULL;
    return curl_easy_header(c,name,0,CURLH_HEADER,-1,&h)==CURLHE_OK &&
        h->amount==1 && !strcmp(h->value,expected);
}
#define OPT(k,v) do{if(curl_easy_setopt(c,CURLOPT_##k,v)!=CURLE_OK)errx(1,#k);}while(0)
static void fetch(CURL *c,long off,long total,const char *tag,const char *hash){
    char range[80],span[128];
    snprintf(range,sizeof range,"%ld-%ld",off,off+(long)limit-1);
    snprintf(span,sizeof span,"bytes %s/%ld",range,total);
    OPT(RANGE,range);
    OPT(MAXFILESIZE_LARGE,(curl_off_t)limit);
    for(int i=0;i<3;i++){
        used=0;
        CURLcode rc=curl_easy_perform(c);
        long status=0;
        curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
        if(status==200 || status==412 || status==416)
            errx(76,"HTTP %ld: recheck offer; never append this response",status);
        if(status==206){
            if(!header(c,"ETag",tag)||!header(c,"Content-Range",span))
                errx(76,"incorrect ETag or Content-Range");
            if(rc==CURLE_OK && used==limit && matches(hash))return;
        }else if(status>=400 && status<500 && status!=429)
            errx(1,"download denied HTTP %ld",status);
        fprintf(stderr,"retry offset=%ld status=%ld curl=%d bytes=%zu\n",off,status,rc,used);
        if(i<2)sleep(1u<<i);
    }
    errx(1,"block rejected; resume later");
}
static void space(int fd,long remaining){
    struct statvfs s;
    if(fstatvfs(fd,&s))err(1,"space");
    if((unsigned long long)s.f_bavail*s.f_frsize<RESERVE+remaining)
        errx(1,"preserve 24 MiB for data");
}
static void line(FILE *f,char *s,size_t n){
    if(!fgets(s,n,f)||!strchr(s,'\n'))errx(1,"short index");
    s[strcspn(s,"\n")]=0;
}
int main(int argc,char **argv){
    if(argc!=4||strlen(argv[1])!=64||strspn(argv[1],"0123456789abcdef")!=64)return 64;
    char *end;
    long total=strtol(argv[2],&end,10);
    if(*end||total<=0||total>2147483647L)return 64;
    FILE *index=fopen(argv[3],"r");
    if(!index)err(1,"index");
    char top[160],want[160],tag[68],cond[90],url[160];
    line(index,top,sizeof top);
    snprintf(want,sizeof want,"K7CHUNK1 %s %ld %ld",argv[1],total,BLOCK);
    if(strcmp(top,want))errx(1,"index not for this release");
    snprintf(tag,sizeof tag,"\"%s\"",argv[1]);
    snprintf(cond,sizeof cond,"If-Match: %s",tag);
    snprintf(url,sizeof url,URL "%s",argv[1]);
    if(curl_global_init(CURL_GLOBAL_DEFAULT))return 1;
    CURL *c=curl_easy_init();
    struct curl_slist *headers=curl_slist_append(NULL,cond);
    if(!c||!headers)return 1;
    OPT(URL,url);OPT(PROXY,"");OPT(HTTPHEADER,headers);OPT(WRITEFUNCTION,receive);
    OPT(CAINFO,"/etc/k7-release/tls.pem");
    OPT(SSLCERT,"/data/k7-identity/client.crt");
    OPT(SSLKEY,"/data/k7-identity/client.key");
    OPT(SSLVERSION,(long)CURL_SSLVERSION_TLSv1_3);
    OPT(CONNECTTIMEOUT,5L);OPT(TIMEOUT,45L);
    int dir=open(".",O_DIRECTORY|O_RDONLY);
    int fd=open(PACKAGE,O_RDWR|O_CREAT|O_NOFOLLOW,0600);
    struct stat st;
    if(dir<0||fd<0||fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1)errx(1,"unsafe cache");
    if(st.st_size>total && ftruncate(fd,total))err(1,"shrink");
    if(fsync(dir))err(1,"directory");
    long reused=0,received=0;
    for(long off=0;off<total;off+=BLOCK){
        char hash[80];
        line(index,hash,sizeof hash);
        if(strlen(hash)!=64||strspn(hash,"0123456789abcdef")!=64)errx(1,"digest");
        limit=total-off>BLOCK?BLOCK:total-off;
        ssize_t n=pread(fd,data,limit,off);
        if(n<0)err(1,"read");
        if((size_t)n==limit && matches(hash)){reused+=n;continue;}
        space(fd,st.st_size>off?total-st.st_size:total-off);
        fetch(c,off,total,tag,hash);
        if(pwrite(fd,data,limit,off)!=(ssize_t)limit||fdatasync(fd))err(1,"persist");
        received+=limit;
        printf("verified=%ld/%ld offset=%ld\n",off+(long)limit,total,off);
        fflush(stdout);
    }
    if(fgetc(index)!=EOF||ferror(index)||fsync(fd)||close(fd))errx(1,"finalize");
    printf("reused=%ld received=%ld total=%ld\n",reused,received,total);
    close(dir);fclose(index);curl_slist_free_all(headers);curl_easy_cleanup(c);curl_global_cleanup();
    return 0;
}
