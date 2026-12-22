#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
int main(void){
 char path[]="/data/.g12.XXXXXX";
 char buf[65536]={0};
 int fd=mkstemp(path);
 if(fd<0||unlink(path))return 1;
 for(int i=0;i<60;i++){
  buf[0]=i;
  for(int j=0;j<4;j++)if(pwrite(fd,buf,sizeof(buf),j*sizeof(buf))!=sizeof(buf))return 2;
  if(fdatasync(fd))return 3;
  usleep(180000);
 }
 puts("60 x 256KiB fdatasync ok");
 return close(fd)!=0;
}
