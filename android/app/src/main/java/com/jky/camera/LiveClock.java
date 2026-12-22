package com.jky.camera;

/** Drain excess media time on the common audio/video clock, with hysteresis. */
final class LiveClock {
    static final float MAX_SPEED=1.25f;
    private int bufferedTicks;
    private long holdUntil;
    private boolean catchingUp;
    private long started;
    private long startBuffer;
    private boolean burst;
    private boolean startup=true;

    float update(long now, boolean playing, long queuedMs) {
        return update(now,playing,queuedMs,false);
    }
    float update(long now,boolean playing,long queuedMs,boolean local) {
        if (!playing || queuedMs < (local?40:85)) {
            holdUntil = now + (local?150:3000);
            bufferedTicks = 0;
            catchingUp = false;
            return 1f;
        }
        if (now < holdUntil) return 1f;
        if (local && queuedMs < 150) startup=false;
        if (queuedMs < (local?122:125)) catchingUp = false;
        bufferedTicks = queuedMs > 165 ? Math.min(2, bufferedTicks + 1) : 0;
        if (!catchingUp && (bufferedTicks == 2 || queuedMs > 650)) {
            catchingUp = true;
            started = now;
            startBuffer = queuedMs;
            burst = false;
        }
        if (!catchingUp) return 1f;
        // A burst during an existing slow correction needs a fresh progress
        // baseline. Arm only once so a slow output cannot keep resetting it.
        if (local && !burst && queuedMs >= 400) {
            burst = true;
            started = now;
            startBuffer = queuedMs;
        }
        // An output-device floor cannot be drained by continuous time stretching.
        if (now - started >= 8000 || (now - started >= 3000 && queuedMs > startBuffer - 40)) {
            holdUntil = now + (local?1500:10000);
            catchingUp = false;
            bufferedTicks = 0;
            return 1f;
        }
        // A late first keyframe can leave several hundred ms of audio queued.
        // Temporarily drain both tracks together without discarding HEVC references.
        if (local && startup && now-started<2200 && queuedMs>180 && queuedMs<=400) return 1.12f;
        if (local && burst && now-started<5500) {
            if (queuedMs>600) return MAX_SPEED;
            if (queuedMs>260) return 1.15f;
        }
        if (local) return queuedMs>320?1.08f:(queuedMs>180?1.05f:1.02f);
        if (queuedMs > 800) return 1.08f;
        return queuedMs > 360 ? 1.04f : 1.02f;
    }
}
