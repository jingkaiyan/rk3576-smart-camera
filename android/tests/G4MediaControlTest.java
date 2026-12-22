package com.jky.camera;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;

/** Repeated high/low handover: old release and next open use one live FIFO. */
public final class G4MediaControlTest {
    public static void main(String[] args) throws Exception {
        int count=100;
        CountDownLatch done=new CountDownLatch(count*2);
        List<String> actual=Collections.synchronizedList(new ArrayList<>());
        Set<Long> workers=Collections.synchronizedSet(new HashSet<>());
        List<String> expected=new ArrayList<>();
        for(int i=0;i<count;i++){
            final String label=(i%2==0?"1080:":"720:")+i;
            Executor sessionControl=G4MediaControl.serial();
            for(String operation:new String[]{"open:","release:"}){
                final String row=operation+label;expected.add(row);
                sessionControl.execute(()->{
                    workers.add(Thread.currentThread().getId());
                    actual.add(row);done.countDown();
                });
            }
        }
        if(!done.await(4,TimeUnit.SECONDS) || !actual.equals(expected) || workers.size()!=1)
            throw new AssertionError("lost or reordered control handover, or worker count changed");
        System.out.println("G4 control: 100 alternating sessions, 200 ordered open/release tasks, 1 worker: PASS");
    }
}
