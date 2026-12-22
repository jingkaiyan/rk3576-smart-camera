#include <stdio.h>
#include <string.h>
#include <zlib.h>
#include <stdint.h>
static uint32_t get_unaligned_le32(const unsigned char *p) {
 return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
#include "k7-select.h"
int main(void) {
 unsigned char b[1024];
 while(fread(b,1,sizeof b,stdin)==sizeof b)printf("%d\n",k7_choose(b,b+512));
 return 0;
}
