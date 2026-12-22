#include <memalign.h>
#include <asm/unaligned.h>
#include "k7-select.h"

static char *k7_fit_name(struct blk_desc *dev)
{
    static char *names[] = {"boot","boot_b","hdr_a","hdr_b"};
    static char *chosen;
    disk_partition_t ctrl;
    int i;
    ALLOC_CACHE_ALIGN_BUFFER(u8, records, 1024);
    if (chosen)
        return chosen;
    if (dev->blksz != 512 ||
        part_get_info_by_name_strict(dev,"k7ctrl",&ctrl)<0 ||
        ctrl.size < 129)
        return PART_RECOVERY;
    memset(records,0,1024);
    for (i=0;i<2;i++)
        if (blk_dread(dev,ctrl.start+128*i,1,records+512*i)!=1)
            memset(records+512*i,0,512);
    i=k7_choose(records,records+512);
    chosen=i<0 ? PART_RECOVERY : names[i];
    printf("K7-F12 FIT=%s\n",chosen);
    return chosen;
}
