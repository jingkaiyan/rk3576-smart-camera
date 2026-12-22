package com.jky.camera;

import java.util.concurrent.Executor;
import java.util.concurrent.Executors;

/** App-process lifetime queue. A session may enqueue release; it cannot terminate the queue.
 * FIFO keeps the old ticket release ahead of the next open during a profile change. */
final class G4MediaControl {
    private G4MediaControl() {}
    private static final Executor SERIAL = Executors.newSingleThreadExecutor(task -> {
        Thread worker = new Thread(task, "k7-srt-control");
        worker.setDaemon(true);
        return worker;
    });
    static Executor serial() { return SERIAL; }
}
