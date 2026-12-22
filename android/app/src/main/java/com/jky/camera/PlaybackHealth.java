package com.jky.camera;

/** Per-route playback health. Never count the first partial sampling interval. */
final class PlaybackHealth {
    private int bad, good;
    private long previous;
    void reset(long now) { previous=now; bad=good=0; }
    int sample(long now, int target, int fps, long bufferedMs, int upgradeSeconds) {
        long dt=now-previous;
        previous=now;
        if(dt<600 || dt>2500 || fps<0 || target<=0) {
            reset(now);
            return 0;
        }
        boolean slow=fps*5<target*4 || bufferedMs>1200;
        bad=slow ? bad+1 : 0;
        good=!slow && fps*10>=target*9 && bufferedMs<500 ? good+(int)dt : 0;
        if(bad>=3) return -1;
        return good>=upgradeSeconds*1000L ? 1 : 0;
    }
}
