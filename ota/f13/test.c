#define HOST_TEST
#include "bootctl.c"
#include <assert.h>
static int cuts;
static void check_cut(unsigned char *raw,int i,const unsigned char *next)
{
    unsigned char tmp[1024];
    for(int k=0;k<=512;k++) {
        memcpy(tmp,raw,1024);
        memcpy(tmp+512*(1-i),next,k);
        int best=newest(tmp);
        assert(best>=0);
        assert(!memcmp(tmp+512*best,raw+i*512,512)||!memcmp(tmp+512*best,next,512));
        if(k==512) assert(best!=i);
        cuts++;
    }
    memcpy(raw+512*(1-i),next,512);
}
int main(void)
{
    unsigned char raw[1024]={0}, next[512],old[512]={0};
    assert(newest(raw)==-1);
    for(int base=0;base<4;base++){
        memset(raw,0,1024);
        memcpy(raw,"K7AB",4); raw[4]=1;raw[5]=base%2;raw[6]=base/2;
        put_unaligned_le32(10,raw+8);
        put_unaligned_le32(crc32(0,raw,508),raw+508);
        assert(newest(raw)==0&&stable(raw)==(unsigned)base);
        assert(!encode_state(next,raw,base,base^1,2));
        check_cut(raw,0,next);
        for(int i=1;i>=0;i--) {
            unsigned char good[1024];
            assert(!debit(next,raw+512*i));
            assert(next[7]==i&&pending(next));
            check_cut(raw,i,next);
            memcpy(good,raw,1024);
            assert(!encode_state(next,good+512*(1-i),base^1,K7_NONE,0));
            check_cut(good,1-i,next);
            assert(!pending(next)&&stable(next)==(unsigned)(base^1));
        }
        assert(!debit(next,raw+512));
        check_cut(raw,1,next);
        assert(!pending(raw)&&stable(raw)==(unsigned)base);
        assert(!encode_state(raw+512,old,base^1,K7_NONE,0));
        assert(!encode_state(raw,old,base,K7_NONE,0));
        assert(newest(raw)==-1);
        for(int k=0;k<512;k++) {
            raw[k]^=1; assert(newest(raw)==1); raw[k]^=1;
        }
        assert(encode_state(next,old,base,base^1,3));
    }
    printf("PASS %d interrupted writes, 2048 corruptions, conflicts, retry and confirmation\n",cuts);
}
