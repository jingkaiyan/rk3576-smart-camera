package com.jky.camera;

import android.content.Context;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import java.net.InetAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;

/** Bounded hint only. No binding, credential, URL or trust decision comes from DNS-SD. */
@SuppressWarnings("deprecation")
final class G4DnsSd {
    static InetAddress hint(Context context, NetworkInterface nic) {
        NsdManager manager=context.getSystemService(NsdManager.class);
        if(manager==null)return null;
        AtomicReference<InetAddress> answer=new AtomicReference<>();
        AtomicBoolean open=new AtomicBoolean(true),resolving=new AtomicBoolean(false);
        CountDownLatch done=new CountDownLatch(1);
        NsdManager.DiscoveryListener listener=new NsdManager.DiscoveryListener(){
            public void onDiscoveryStarted(String type){}
            public void onServiceLost(NsdServiceInfo info){}
            public void onDiscoveryStopped(String type){done.countDown();}
            public void onStartDiscoveryFailed(String type,int error){done.countDown();}
            public void onStopDiscoveryFailed(String type,int error){done.countDown();}
            public void onServiceFound(NsdServiceInfo info){
                if(!open.get() || !"_k7-view._tcp".equals(info.getServiceType().replaceFirst("\\.$",""))
                        || !resolving.compareAndSet(false,true))return;
                try{manager.resolveService(info,new NsdManager.ResolveListener(){
                    public void onResolveFailed(NsdServiceInfo svc,int err){resolving.set(false);}
                    public void onServiceResolved(NsdServiceInfo svc) {
                        resolving.set(false);
                        InetAddress address=svc.getHost();
                        if(!open.get() || address==null || svc.getPort()!=LanViewer.PORT)return;
                        for(InterfaceAddress a:nic.getInterfaceAddresses()){
                            if(G4LanPrefix.same(a.getAddress().getAddress(),a.getNetworkPrefixLength(),address.getAddress())){
                                answer.set(address);done.countDown();return;
                            }
                        }
                    }
                });}catch(RuntimeException unavailable){resolving.set(false);}
            }
        };
        boolean started=false;
        try {
            manager.discoverServices("_k7-view._tcp.",NsdManager.PROTOCOL_DNS_SD,listener);
            started=true;
            done.await(1100,TimeUnit.MILLISECONDS);
        } catch(InterruptedException e){Thread.currentThread().interrupt();}
          catch(RuntimeException unavailable){/* Existing fallback stays usable. */}
        finally{open.set(false);if(started)try{manager.stopServiceDiscovery(listener);}catch(RuntimeException ignored){}}
        return answer.get();
    }
}
