package com.jky.camera;

import android.content.Context;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.SurfaceView;
import com.google.android.exoplayer2.*;
import com.google.android.exoplayer2.audio.*;
import com.google.android.exoplayer2.mediacodec.MediaCodecAdapter;
import com.google.android.exoplayer2.source.ProgressiveMediaSource;
import com.google.android.exoplayer2.upstream.*;
import com.google.android.exoplayer2.extractor.ts.TsExtractor;
import io.github.thibaultbee.srtdroid.Srt;
import io.github.thibaultbee.srtdroid.enums.SockOpt;
import io.github.thibaultbee.srtdroid.models.Socket;
import java.io.IOException;
import org.json.JSONObject;

/** One read-only SRT ticket per viewing session. HTTPS carries no live media. */
final class SrtSession implements LivePlayer, Player.Listener {
    static { Srt.INSTANCE.startUp(); }
    interface Listener {
        void status(String value);
        void configured(int width, int height, String decoder);
        void rendered(long firstFrameMs,int fps,String route);
    }
    interface Switch { void open(int height,String reason); }
    private static final java.util.concurrent.Executor control=G4MediaControl.serial();
    private final Handler ui=new Handler(Looper.getMainLooper());
    private final GatewayClient api;
    private final Listener listener;
    private final Switch change;
    private final int height, upgradeWait;
    private boolean adaptive;
    private final ExoPlayer player;
    private long start=SystemClock.elapsedRealtime();
    private volatile boolean closed;
    private volatile String ticket;
    private long first, last, lastProgress;
    private int previous, targetFps;
    private long routeGeneration=-1;
    private final PlaybackHealth health=new PlaybackHealth();
    private volatile com.google.android.exoplayer2.util.TimestampAdjuster adjuster;
    private volatile long lastTrace;
    private long audioUs, audioNs;
    private volatile boolean localPath;
    private final boolean trace=android.util.Log.isLoggable("K7Frame",android.util.Log.DEBUG);
    private volatile FrameMeter meter=new FrameMeter();
    private volatile long sampled;
    private volatile int kbps,capacity,rtt,retrans,loss;
    private int prevDrops;
    private volatile float estimatedSpeed=1f;
    private void pace(){
        if(closed)return;
        float target=liveClock.update(SystemClock.elapsedRealtime(),player.isPlaying(),
                player.getTotalBufferedDuration(),localPath);
        estimatedSpeed=target;
        if(player.getPlaybackParameters().speed!=target)player.setPlaybackSpeed(target);
        ui.postDelayed(this::pace,100);
    }
    private JSONObject openRoute() throws IOException {
        if(api.lan!=null)return api.local(height);
        try{return api.post("/api/srt/open/"+height+"?v=2");}
        catch(java.net.ConnectException | java.net.SocketTimeoutException | java.net.UnknownHostException | java.io.EOFException e){
            return api.local(height);
        }
    }
    private boolean switching;
    private android.net.wifi.WifiManager.WifiLock wifiLock;
    private void acquireWifi(Context context){
        if(android.os.Build.VERSION.SDK_INT<29)return;
        android.net.wifi.WifiManager wifi=context.getApplicationContext().getSystemService(android.net.wifi.WifiManager.class);
        if(wifi==null)return;
        try{
            wifiLock=wifi.createWifiLock(android.net.wifi.WifiManager.WIFI_MODE_FULL_LOW_LATENCY,"k7:preview");
            wifiLock.acquire();
        }catch(SecurityException unavailable){wifiLock=null;}
    }
    private LiveClock liveClock = new LiveClock();

    @android.annotation.SuppressLint("WrongConstant") // Platform low-latency flag forwarded by Exo 2.18.
    SrtSession(Context context,GatewayClient gateway,SurfaceView view,Listener listener,
               int height,boolean adaptive,int wait,Switch change) {
        api=gateway; this.listener=listener; this.height=height;
        this.change=change; this.adaptive=adaptive; upgradeWait=wait;
        // Keep reading TS while HEVC waits for the first keyframe. A tiny maxBuffer
        // blocks the extractor on the early audio track and stalls both renderers.
        DefaultRenderersFactory renderers=new DefaultRenderersFactory(context) {
            @Override protected MediaCodecAdapter.Factory getCodecAdapterFactory(){
                MediaCodecAdapter.Factory factory=super.getCodecAdapterFactory();
                return config->{
                    if(android.os.Build.VERSION.SDK_INT>=30 && "video/hevc".equals(config.format.sampleMimeType)
                        && config.codecInfo.capabilities!=null &&
                        config.codecInfo.capabilities.isFeatureSupported("low-latency"))
                        config.mediaFormat.setInteger("low-latency",1);
                    MediaCodecAdapter adapter=factory.createAdapter(config);
                    if(trace && "video/hevc".equals(config.format.sampleMimeType))
                        return new FrameMeter.Codec(adapter);
                    return adapter;
                };
            }
            @Override protected AudioSink buildAudioSink(Context ctx, boolean floats,
                    boolean params, boolean offload) {
                // Keep a single software clock for both tracks. Fast mixer tracks may reject rate changes.
                DefaultAudioTrackBufferSizeProvider sizes=new DefaultAudioTrackBufferSizeProvider.Builder()
                    .setMinPcmBufferDurationUs(20000).setMaxPcmBufferDurationUs(36000)
                    .setPcmBufferMultiplicationFactor(1).build();
                return new ForwardingAudioSink(new DefaultAudioSink.Builder()
                    .setEnableAudioTrackPlaybackParams(false)
                    .setAudioTrackBufferSizeProvider(sizes)
                    .build()){
                    private long offsetUs=C.TIME_UNSET;
                    @Override public void setOutputStreamOffsetUs(long offset){
                        super.setOutputStreamOffsetUs(offset);
                        offsetUs=offset; audioNs=0;
                    }
                    @Override public long getCurrentPositionUs(boolean ended){
                        long position=super.getCurrentPositionUs(ended);
                        if(position!=AudioSink.CURRENT_POSITION_NOT_SET && offsetUs!=C.TIME_UNSET){
                            audioUs=position-offsetUs;
                            audioNs=System.nanoTime();
                        }
                        return position;
                    }
                };
            }
        };
        player=new ExoPlayer.Builder(context,renderers).setLoadControl(new DefaultLoadControl.Builder()
            .setBufferDurationsMs(1800,2400,45,65).setPrioritizeTimeOverSizeThresholds(true).build()).build();
        // Request the fast audio mixer while leaving device selection to Android.
        player.setAudioAttributes(new AudioAttributes.Builder().setUsage(C.USAGE_MEDIA)
            .setContentType(C.AUDIO_CONTENT_TYPE_SPEECH)
            .setFlags(android.media.AudioAttributes.FLAG_LOW_LATENCY).build(),false);
        player.setVideoSurfaceView(view);
        player.setVideoFrameMetadataListener((pts,release,format,media)->{
            if(!android.util.Log.isLoggable("K7Frame",android.util.Log.DEBUG))return;
            com.google.android.exoplayer2.util.TimestampAdjuster clock=adjuster;
            if(clock==null || release-lastTrace<90000000L)return;
            long offset=clock.getTimestampOffsetUs();
            if(offset==C.TIME_UNSET)return;
            lastTrace=release;
            long raw=Math.round((pts-offset)*0.09)&0x1ffffffffL;
            // Both callbacks run on ExoPlayer's playback thread. Compare
            // the sink clock projected to the scheduled video release.
            long nowNs=System.nanoTime();
            long av=audioNs!=0 && nowNs-audioNs<50000000L ?
                pts-audioUs-Math.round((release-audioNs)*estimatedSpeed/1000.0) : Long.MIN_VALUE;
            android.util.Log.d("K7Frame","rxNs="+meter.receive(raw)+" mediaUs="+pts+" avUs="+av+" "+"pts90="+raw+" releaseNs="+release+" monoNs="+System.nanoTime()+" wall="+System.currentTimeMillis());
        });
        player.addListener(this);
        acquireWifi(context);
    }
    public void setSound(boolean on){player.setVolume(on?1f:0f);}
    private void retry(int next,String reason){
        if(closed||switching)return;
        switching=true;
        change.open(next,reason);
    }
    @Override public boolean updatePolicy(int requestedHeight, boolean automatic){
        if(closed || switching || height!=requestedHeight)return false;
        adaptive=automatic;
        health.reset(SystemClock.elapsedRealtime());
        android.util.Log.i("K7Srt","policy only height="+height+" auto="+adaptive);
        return true;
    }
    public void start(){
        control.execute(()->{
            if(closed)return;
            try {
                JSONObject info=openRoute();
                ticket=info.getString("id");
                if(closed){releaseTicket();return;}
                ui.post(()->{
                    if(closed)return;
                    applyRoute(info);
                    ui.postDelayed(this::tick,1000);
                    ui.postDelayed(this::pace,100);
                    ui.postDelayed(this::heartbeat,"local".equals(ticket)?2000:800);
                });
            } catch(Exception e) {
                ui.post(()->retry(e instanceof GatewayClient.LoginRequired?-2:0,"SRT 服务未就绪"));
            }
        });
    }
    private String epoch="", route="";
    private boolean checking;
    private int missed;
    private void applyRoute(JSONObject info){
        String key=info.optString("key");
        long next=info.optLong("generation",0);
        if(closed || key.isEmpty() || next<routeGeneration)return;
        routeGeneration=next;
        targetFps=info.optInt("target_fps",height>=1080?60:30);
        if(key.equals(epoch)){
            route="local".equals(ticket)?"局域网离线观看":("direct".equals(info.optString("route"))?"SRT 直连":"SRS 分发");
            return;
        }
        epoch=key;
        meter=new FrameMeter();
        prevDrops=0;
        sampled=0;
        api.report="";
        start=SystemClock.elapsedRealtime();
        String direct=info.optString("direct_host","");
        String host=info.optString("host");
        int port=info.optInt("port");
        route="direct".equals(info.optString("route"))?"SRT 直连":"SRS 分发";

        if("local".equals(ticket))route="局域网离线观看";
        android.util.Log.i("K7Srt","route="+route+" port="+port);
        first=last=previous=0;
        lastProgress=start;
        health.reset(start);
        liveClock=new LiveClock();
        player.setPlaybackSpeed(1f);
        ProgressiveMediaSource.Factory f=new ProgressiveMediaSource.Factory(
            ()->new Source(host,port,key,direct),()->{
                com.google.android.exoplayer2.util.TimestampAdjuster clock=new com.google.android.exoplayer2.util.TimestampAdjuster(0);
                adjuster=clock;
                return new TsExtractor[]{new TsExtractor(TsExtractor.MODE_SINGLE_PMT,clock,
                    new com.google.android.exoplayer2.extractor.ts.DefaultTsPayloadReaderFactory())};
            }).setContinueLoadingCheckIntervalBytes(8192);
        player.setMediaSource(f.createMediaSource(MediaItem.fromUri("srt://"+host+":"+port+"/camera.ts")));
        player.prepare();
        player.play();
        lastProgress=SystemClock.elapsedRealtime();
    }
    private void heartbeat(){
        if(closed)return;
        refresh(false);
        ui.postDelayed(this::heartbeat,"local".equals(ticket)?2000:800);
    }
    private String previousTicket="";
    private long nextProbe;
    private JSONObject renew(String id,String prior) throws IOException {
        if(api.lan!=null)return api.local(height);
        if("local".equals(id)){
            long now=SystemClock.elapsedRealtime();
            // Renew the 12 s local lease before spending time on a gateway probe.
            JSONObject local;
            try{local=api.local(height,prior);}
            catch(IOException lost){
                // The grant can expire before connectivity returns.
                if(now<nextProbe)throw lost;
                nextProbe=now+6000;
                return api.resume(height,previousTicket);
            }
            if(now>=nextProbe){
                nextProbe=now+6000;
                try{
                    api.probeWatchGateway();
                    return api.resume(height,previousTicket);
                }catch(GatewayClient.LoginRequired denied){throw denied;}
                catch(IOException unavailable){ /* Keep the renewed local lease. */ }
            }
            return local;
        }
        try{return api.post("/api/srt/keep/"+id);}
        catch(java.io.FileNotFoundException expired){return api.resume(height,id);}
        catch(java.net.ConnectException | java.net.SocketTimeoutException | java.net.UnknownHostException | java.io.EOFException e){
            previousTicket=id;
            nextProbe=SystemClock.elapsedRealtime()+6000;
            return api.local(height,prior);
        }
    }
    private void refresh(boolean failed){
        if(checking || closed)return;
        checking=true;
        String id=ticket, prior=epoch;
        control.execute(()->{
            try{
                JSONObject info=renew(id,prior);
                String nextId=info.optString("id",id);
                boolean changed=!nextId.equals(id);
                if(changed){
                    ticket=nextId;
                    android.util.Log.i("K7Srt","offline="+nextId.equals("local"));
                    if(closed){releaseTicket();return;}
                }
                if(failed && !changed && !"local".equals(id) && prior.equals(info.optString("key")) && "direct".equals(info.optString("route")))
                    info=api.post("/api/srt/relay/"+id);
                JSONObject update=info;
                ui.post(()->{
                    checking=false;
                    missed=0;
                    if(closed)return;
                    if(changed)routeGeneration=-1;
                    if(failed && prior.equals(update.optString("key")))retry(0,"重新连接 SRT");
                    else applyRoute(update);
                });
            }catch(Exception e){ui.post(()->{
                checking=false;
                if(closed)return;
                if(e instanceof GatewayClient.LoginRequired)retry(-2,"会话已过期");
                else if(++missed>=2 && (failed || SystemClock.elapsedRealtime()-lastProgress>2200))retry(0,"重新建立观看会话");
            });}
        });
    }
    private synchronized void releaseTicket(){
        if(ticket==null)return;
        try{if(!"local".equals(ticket))api.post("/api/srt/close/"+ticket);}catch(IOException ignored){}
        ticket=null;
    }
    public void close(){
        closed=true;
        if(wifiLock!=null && wifiLock.isHeld())wifiLock.release();
        ui.removeCallbacksAndMessages(null);
        player.removeListener(this);
        player.release();
        control.execute(this::releaseTicket);
        // This session releases its own ticket; later sessions share the ordered control lane.
    }
    @Override public void onPlayerError(PlaybackException error){
        android.util.Log.w("K7Srt","playback error "+error.getErrorCodeName());
        refresh(true);
    }
    @Override public void onRenderedFirstFrame(){
        if(first==0)first=SystemClock.elapsedRealtime()-start;
    }
    private void tick(){
        if(closed)return;
        long now=SystemClock.elapsedRealtime();
        Format v=player.getVideoFormat(), a=player.getAudioFormat();
        com.google.android.exoplayer2.decoder.DecoderCounters dc=player.getVideoDecoderCounters();
        if(dc!=null && v!=null && first>0){
            dc.ensureUpdated();
            int frames=dc.renderedOutputBufferCount;
            int fps=last==0?0:(int)Math.round((frames-previous)*1000.0/Math.max(1,now-last));
            if(frames>previous)lastProgress=now;
            previous=frames;
            long buffer=player.getTotalBufferedDuration();
            // Drain a transient backlog on the shared A/V clock without dropping HEVC references.
            float speed=player.getPlaybackParameters().speed;
            float target=speed;
            if(last!=0){
                String format=v.sampleMimeType+" / "+(a==null?"…":a.sampleMimeType);
                listener.configured(v.width,v.height,format+" · 缓冲 "+buffer+" ms");
                listener.rendered(first,fps,route);
                android.util.Log.i("K7Srt",format+" height="+v.height+" target="+targetFps+" fps="+fps+" buffer="+buffer+" first="+first+" speed="+target);
                api.report=now-sampled<2200 && sampled!=0 ?
                    LinkReport.sample(kbps,capacity,rtt,retrans,loss,fps,targetFps,
                                      dc.droppedBufferCount-prevDrops,buffer):"";
                prevDrops=dc.droppedBufferCount;
                api.reportTime=now;
                if(trace)android.util.Log.d("K7Frame","feedback="+api.report+" rtt="+rtt+" resent="+retrans+" lost="+loss);
                int decision=health.sample(now,targetFps,fps,buffer,upgradeWait);
                if(decision<0 && adaptive && height>720)retry(720,"播放跟不上目标帧率，降低码率");
                else if(decision>0 && adaptive && height<1080)
                    retry(1080,"播放恢复稳定，提高画质");
            }else health.reset(now);
            last=now;
        }
        if(now-lastProgress>8000)retry(adaptive && height>720?720:0,"等待视频超时");
        else ui.postDelayed(this::tick,1000);
    }

    private final class Source extends BaseDataSource {
        final String host,key,direct;
        final int port;
        final byte[] packet=new byte[2048];
        Socket socket;
        Uri uri;
        int pos,end;
        long statAt;
        final FrameMeter own=meter;
        Source(String host,int port,String key,String direct){super(true);this.direct=direct;this.host=host;this.port=port;this.key=key;}
        @Override public long open(DataSpec spec) throws IOException {
            transferInitializing(spec);
            boolean local=!direct.isEmpty() && !direct.equals(host);
            boolean lanOnly=direct.isEmpty() && port==18983;
            for(;;){
              try{
                socket=new Socket();
                socket.setSockFlag(SockOpt.PBKEYLEN,16);
                socket.setSockFlag(SockOpt.PASSPHRASE,key);
                socket.setSockFlag(SockOpt.LATENCY,(local||lanOnly)?18:170);
                socket.setSockFlag(SockOpt.RCVTIMEO,1800);
                socket.setSockFlag(SockOpt.CONNTIMEO,local?600:2500);
                socket.connect(local?direct:host,port);
                localPath=local||lanOnly;
                android.util.Log.i("K7Srt",(local||lanOnly)?"path=lan":"path=tail");
                uri=spec.uri;
                transferStarted(spec);
                return C.LENGTH_UNSET;
            }catch(Exception e){
                close();
                if(local){local=false;continue;}
                android.util.Log.w("K7Srt","open failed "+e.getClass().getSimpleName());
                throw new IOException("SRT 连接失败",e);
              }
            }
        }
        @Override public int read(byte[] data,int offset,int length)throws IOException{
            if(length==0)return 0;
            if(pos==end){
                try{end=socket.recv(packet,0,packet.length).first;pos=0;}
                catch(Exception e){throw new IOException("SRT 接收失败",e);}
                if(end<=0)throw new IOException("SRT 连接已关闭");
                if(trace)own.received(packet,end);
                long now=SystemClock.elapsedRealtime();
                if(own==meter && now-statAt>=950){
                    try{
                        io.github.thibaultbee.srtdroid.models.Stats stats=socket.bstats(true);
                        kbps=(int)(stats.getMbpsRecvRate()*1000);
                        capacity=(int)(stats.getMbpsBandwidth()*1000);
                        rtt=(int)stats.getMsRTT();
                        retrans=stats.getPktRcvRetrans();
                        loss=stats.getPktRcvDrop();
                        sampled=statAt==0?0:now;
                    }catch(RuntimeException unavailable){sampled=0;}
                    statAt=now;
                }
            }
            int n=Math.min(length,end-pos);
            System.arraycopy(packet,pos,data,offset,n);
            pos+=n; bytesTransferred(n);
            return n;
        }
        @Override public Uri getUri(){return uri;}
        @Override public void close(){
            if(socket!=null){socket.close();socket=null;}
            if(uri!=null){uri=null;transferEnded();}
            pos=end=0;
        }
    }
}
