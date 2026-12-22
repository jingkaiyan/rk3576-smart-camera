package com.jky.camera;

/** Keep decoder pressure separate from network congestion. Units are kb/s and ms. */
final class LinkReport {
    static String sample(int goodput,int capacity,int rtt,int retrans,int lost,int fps,int expected,
                         int skipped,long buffer) {
        if(goodput<=0 || expected<=0 || fps<0)return "";
        boolean slow=fps*5<expected*4;
        boolean network=lost>0 || retrans>=5 || (rtt>120 && slow) ||
                (capacity>0 && capacity<goodput && slow);
        int state=network?1:(slow || skipped>2 || buffer>450?2:0);
        return state+"a"+Math.min(100000,goodput)+"a"+Math.min(100000,Math.max(0,capacity));
    }
}
