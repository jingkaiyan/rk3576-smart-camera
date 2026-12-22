#include <memalign.h>
#include <asm/unaligned.h>
#include <asm/io.h>
#include "k7-state.h"

/* K7 RK3576 only. Same TOP/restart sequence as rockchip_wdt.c.
 * WDT0 at 24 MHz, TOP 15 gives ~89s until hardware reset. */
static int k7_arm(void)
{
    u8 __iomem *w=(u8 __iomem *)0x2ace0000UL;
    writel(0xff,w+4);
    writel((readl(w)&~2U)|1U,w);
    writel(0x76,w+12);
    return (readl(w)&3)==1 && (readl(w+4)&15)==15;
}

static char *k7_fit_name(struct blk_desc *dev)
{
    static char *names[]={"boot","boot_b","hdr_a","hdr_b"};
    static char *chosen;
    disk_partition_t ctrl;
    int i,slot,which;
    unsigned char *cur;
    lbaint_t dst;
    char args[120];
    ALLOC_CACHE_ALIGN_BUFFER(u8, buf, 2048);
    if (chosen) return chosen;
    chosen=PART_RECOVERY;
    if (dev->blksz!=512 ||
        part_get_info_by_name_strict(dev,"k7ctrl",&ctrl)<0 ||
        ctrl.size!=8192) return chosen;
    for (i=0;i<2;i++)
        if (blk_dread(dev,ctrl.start+128*i,1,buf+512*i)!=1)
            memset(buf+512*i,0,512);
    which=newest(buf);
    if (which<0) return chosen;
    cur=buf+512*which;
    slot=stable(cur);
    if (pending(cur)) {
        dst=ctrl.start+128*(1-which);
        if (debit(buf+1024,cur) ||
            blk_dwrite(dev,dst,1,buf+1024)!=1 ||
            blk_dread(dev,dst,1,buf+1536)!=1 ||
            memcmp(buf+1024,buf+1536,512))
            return chosen;
        cur=buf+1024;
        if (pending(cur)) {
            if (!k7_arm()) return chosen;
            slot=cur[6];
        }
    }
    /* Only a confirmed root may request recovery. Trials spend their budget first. */
    if (!pending(cur)) {
        char mark[64];
        int len=snprintf(mark,sizeof(mark),"K7ROOT %u %c\n",generation(cur),'a'+(slot&1));
        if (blk_dread(dev,ctrl.start+256,1,buf+1536)!=1 ||
            !memcmp(buf+1536,mark,len)) return chosen;
    }
    snprintf(args,sizeof(args),"k7.ab=%u k7.trial=%d watchdog.open_timeout=45",
             generation(cur),pending(cur));
    env_update("bootargs",args);
    chosen=names[slot];
    printf("K7-G6 FIT=%s %s\n",chosen,args);
    return chosen;
}
