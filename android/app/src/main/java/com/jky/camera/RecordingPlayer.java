package com.jky.camera;

import android.content.Context;
import android.graphics.Color;
import android.media.MediaDataSource;
import android.media.MediaPlayer;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.*;
import java.io.*;
import java.net.HttpURLConnection;
import java.util.Locale;

/** Seekable MP4 playback. Keep the sequential media stream open while the extractor
 * reads the index at the end of older recordings. No file is written on the phone. */
final class RecordingPlayer extends LinearLayout implements SurfaceHolder.Callback {
    private final MediaPlayer player = new MediaPlayer();
    private final Source source;
    private final TextView status;
    private final Button toggle;
    private final SeekBar seek;
    private final SurfaceView video;
    private final long opened = SystemClock.elapsedRealtime();
    private boolean ready, closed, preparing, dragging, paused;

    RecordingPlayer(Context context, GatewayClient gateway, String id, long size, Runnable back) {
        super(context);
        source = new Source(gateway, id, size);
        setOrientation(VERTICAL);
        setBackgroundColor(0xff08142a);
        int gap = (int)(16 * getResources().getDisplayMetrics().density);
        setPadding(gap,gap,gap,gap);
        Button exit = button("‹   录像回看");
        exit.setOnClickListener(v -> back.run());
        addView(exit,-2,-2);
        FrameLayout frame = new FrameLayout(context);
        addView(frame,new LayoutParams(-1,0,1));
        video = new SurfaceView(context);
        video.getHolder().addCallback(this);
        frame.addView(video,new FrameLayout.LayoutParams(-1,-1,Gravity.CENTER));
        frame.addOnLayoutChangeListener((v,l,t,r,b,ol,ot,or,ob) -> {
            int width = Math.min(r-l,(b-t)*16/9);
            video.setLayoutParams(new FrameLayout.LayoutParams(width,width*9/16,Gravity.CENTER));
        });
        status = new TextView(context);
        status.setTextColor(Color.WHITE);
        status.setText("正在打开录像…");
        addView(status);
        seek = new SeekBar(context);
        seek.setEnabled(false);
        addView(seek,-1,3*gap);
        toggle = button("暂停");
        toggle.setEnabled(false);
        addView(toggle,-1,-2);
        toggle.setOnClickListener(v -> {
            if (player.isPlaying()) pause();
            else {paused=false;player.start();toggle.setText("暂停");}
        });
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener(){
            public void onProgressChanged(SeekBar bar,int ms,boolean user) {}
            public void onStartTrackingTouch(SeekBar bar){dragging=true;}
            public void onStopTrackingTouch(SeekBar bar){
                dragging=false;
                if(ready) player.seekTo(bar.getProgress(),MediaPlayer.SEEK_CLOSEST_SYNC);
            }
        });
        player.setOnErrorListener((mp,what,extra) -> {failed();return true;});
        player.setOnPreparedListener(mp -> {
            if(closed) return;
            ready=true;
            seek.setMax(mp.getDuration());
            seek.setEnabled(true);
            toggle.setEnabled(true);
            android.util.Log.i("K7Replay","prepare_ms="+(SystemClock.elapsedRealtime()-opened));
            // Older files may start between IDRs. Align audio and video to the first sync sample.
            mp.setOnSeekCompleteListener(p -> {
                p.setOnSeekCompleteListener(null);
                if(!closed && !paused) p.start();
                else toggle.setText("继续");
            });
            mp.seekTo(0L,MediaPlayer.SEEK_NEXT_SYNC);
            tick();
        });
        player.setOnCompletionListener(mp -> toggle.setText("重新播放"));
        player.setOnInfoListener((mp,event,extra) -> {
            if(event==MediaPlayer.MEDIA_INFO_VIDEO_RENDERING_START)
                android.util.Log.i("K7Replay","first_frame_ms="+(SystemClock.elapsedRealtime()-opened));
            return false;
        });
    }

    private Button button(String title) {
        Button view = new Button(getContext());
        view.setText(title);
        view.setTextColor(Color.WHITE);
        view.setBackgroundColor(0xff192e49);
        return view;
    }

    private static String time(int ms) {
        return String.format(Locale.ROOT,"%02d:%02d",ms/60000,ms/1000%60);
    }

    private void tick() {
        if (!ready || closed) return;
        if (!dragging) seek.setProgress(player.getCurrentPosition());
        status.setText(String.format(Locale.ROOT,"%s   /   %s",time(seek.getProgress()),time(seek.getMax())));
        postDelayed(this::tick,400);
    }

    private void failed() {
        ready=false;
        seek.setEnabled(false);
        toggle.setEnabled(false);
        status.setText("无法打开这段录像，请检查网络或选择其他录像");
    }

    void pause() {
        paused=true;
        if(ready && player.isPlaying()) player.pause();
        toggle.setText("继续");
    }

    public void surfaceCreated(SurfaceHolder holder) {
        if (closed) return;
        player.setDisplay(holder);
        if (preparing) return;
        preparing=true;
        try {
            player.setDataSource(source);
            player.prepareAsync();
        } catch (IllegalArgumentException | IllegalStateException error) {failed();}
    }
    public void surfaceChanged(SurfaceHolder h,int f,int w,int t) {}
    public void surfaceDestroyed(SurfaceHolder holder) {
        if (!closed) player.setDisplay(null);
    }
    void close() {
        if(closed) return;
        closed=true;
        ready=false;
        source.close();
        player.release();
    }

    private static final class Source extends MediaDataSource {
        private final GatewayClient gateway;
        private final String path;
        private final long size;
        // An MP4 extractor alternates audio and video reads. A backward read within
        // the interleave window must not tear down the active HTTP connection.
        private final byte[] ring=new byte[8*1024*1024];
        private long start,end;
        private byte[] index;
        private volatile HttpURLConnection connection;
        private volatile boolean closed;
        private InputStream stream;
        private int requests;

        Source(GatewayClient gateway,String id,long size) {
            this.gateway=gateway;
            this.path="/api/recordings/"+id+"/file";
            this.size=size;
        }
        public long getSize(){return size;}

        private HttpURLConnection open(long from) throws IOException {
            HttpURLConnection c=gateway.connection(path);
            c.setRequestProperty("Range","bytes="+from+"-");
            int code=c.getResponseCode();
            String range=c.getHeaderField("Content-Range");
            if (closed || code!=206 || range==null || !range.startsWith("bytes "+from+"-")) {
                c.disconnect();
                throw new IOException("录像分段读取失败");
            }
            android.util.Log.i("K7Replay","range_start="+from);
            requests++;
            return c;
        }

        public synchronized int readAt(long pos,byte[] target,int offset,int length) throws IOException {
            if(closed || pos<0 || pos>=size) return -1;
            if(length==0) return 0;
            if(index!=null && pos>=size-index.length) {
                int count=(int)Math.min(size-pos,length);
                System.arraycopy(index,(int)(pos-size+index.length),target,offset,count);
                return count;
            }
            if(pos>end+65536 && size-pos<512*1024) {
                byte[] metadata=new byte[(int)(size-pos)];
                HttpURLConnection last=open(pos);
                try(DataInputStream in=new DataInputStream(last.getInputStream())) {
                    in.readFully(metadata);
                    index=metadata;
                } finally {last.disconnect();}
                int count=Math.min(metadata.length,length);
                System.arraycopy(metadata,0,target,offset,count);
                return count;
            }
            if(stream==null || pos<start || pos>end+2*1024*1024) {
                if(connection!=null) connection.disconnect();
                connection=open(pos);
                stream=connection.getInputStream();
                start=end=pos;
            }
            long goal=pos+Math.min(Math.min(length,32768),size-pos);
            while(end<goal) {
                int slot=(int)(end%ring.length);
                int n=stream.read(ring,slot,Math.min(65536,ring.length-slot));
                if(n<=0) break;
                end+=n;
                start=Math.max(start,end-ring.length);
            }
            if(end<=pos) return -1;
            int count=(int)Math.min(length,end-pos);
            int slot=(int)(pos%ring.length);
            int first=Math.min(count,ring.length-slot);
            System.arraycopy(ring,slot,target,offset,first);
            if(first<count) System.arraycopy(ring,0,target,offset+first,count-first);
            return count;
        }
        public void close() {
            if(closed) return;
            closed=true;
            android.util.Log.i("K7Replay","requests="+requests+" bytes_to="+end);
            HttpURLConnection c=connection;
            if(c!=null) c.disconnect();
        }
    }
}

