#define HOST_TEST
#include "bootctl.c"
#include <assert.h>
typedef unsigned char u8;
typedef unsigned long lbaint_t;
struct blk_desc {int blksz;};
typedef struct {int size,start;} disk_partition_t;
static u8 disk[3][512];
static int bad_write,arm=1;
#define ALLOC_CACHE_ALIGN_BUFFER(t,n,s) t n[s]
#define PART_RECOVERY "recovery"
#define part_get_info_by_name_strict(dev,n,p) (*(p)=(disk_partition_t){8192,0},0)
#define env_update(n,a) ((void)0)
#define k7_arm() arm
#define blk_dread(dev,l,n,p) (memcpy(p,disk[(l)/128],512),1)
#define blk_dwrite(dev,l,n,p) (bad_write ? 0 : (memcpy(disk[(l)/128],p,512),1))
#include "selector-body.h"
int main(void){
    struct blk_desc dev={512};
#define EXPECT(s) assert(!strcmp(k7_fit_name(&dev),s))
    EXPECT("recovery");
    u8 empty[512]={0};
    for(int i=0;i<2;i++){
        memset(disk,0,sizeof disk);
        assert(!encode_state(disk[0],empty,i,i^1,2));
        bad_write=1;EXPECT("recovery");bad_write=0;
        EXPECT(i?"boot":"boot_b");
        EXPECT(i?"boot":"boot_b");
        EXPECT(i?"boot_b":"boot");
        sprintf((char*)disk[2],"K7ROOT 3 %c\n",'a'+i);
        EXPECT(i?"boot_b":"boot");
        sprintf((char*)disk[2],"K7ROOT 4 %c\n",'a'+i);
        EXPECT("recovery");
        assert(!encode_state(disk[0],disk[1],i,K7_NONE,0));
        EXPECT(i?"boot_b":"boot");
    }
    puts("PASS selector both slots, debit, exhaustion, stable failure, stale marker, control faults");
}
