package com.jky.camera;

import com.google.android.exoplayer2.mediacodec.MediaCodecAdapter;
import com.google.android.exoplayer2.decoder.CryptoInfo;
import android.media.MediaCodec;
import java.nio.ByteBuffer;

/** Instrumentation only. No picture copies, no cross-stream timestamp guessing. */
final class FrameMeter {
    private final long[] pts=new long[256],rx=new long[256];
    private int cursor;
    synchronized void received(byte[] data,int length){
        for(int i=0;i+188<=length;i+=188){
            if(data[i]!=0x47 || (data[i+1]&0x40)==0 || (data[i+3]&16)==0)continue;
            int h=i+((data[i+3]&32)!=0?5+(data[i+4]&255):4);
            if(h+14>i+188 || data[h]!=0 || data[h+1]!=0 || data[h+2]!=1 ||
                (data[h+3]&240)!=224 || (data[h+7]&128)==0 || (data[h+8]&255)<5)continue;
            int q=h+9;
            int slot=cursor++ & 255;
            pts[slot]=((data[q]&14L)<<29)|((data[q+1]&255L)<<22)|((data[q+2]&254L)<<14)|
                    ((data[q+3]&255L)<<7)|((data[q+4]&255L)>>1);
            rx[slot]=System.nanoTime();
        }
    }
    synchronized long receive(long raw){
        long found=0;
        for(int i=0;i<256;i++)if(pts[i]==raw && rx[i]!=0){
            if(found!=0)return 0;
            found=rx[i];
        }
        return found;
    }
    static final class Codec implements MediaCodecAdapter {
        final MediaCodecAdapter inner;
        Codec(MediaCodecAdapter adapter){
            inner=adapter;
            inner.setOnFrameRenderedListener((codec,t,n)->log("present",t,n),
                new android.os.Handler(android.os.Looper.getMainLooper()));
        }
        private void log(String stage,long t,long ns){
            android.util.Log.d("K7Frame","stage="+stage+" codecUs="+t+" ns="+ns);
        }
        public int dequeueInputBufferIndex(){return inner.dequeueInputBufferIndex();}
        public int dequeueOutputBufferIndex(MediaCodec.BufferInfo b){
            int id=inner.dequeueOutputBufferIndex(b);
            if(id>=0)log("decode",b.presentationTimeUs,System.nanoTime());
            return id;
        }
        public android.media.MediaFormat getOutputFormat(){return inner.getOutputFormat();}
        public ByteBuffer getInputBuffer(int i){return inner.getInputBuffer(i);}
        public ByteBuffer getOutputBuffer(int i){return inner.getOutputBuffer(i);}
        public void queueInputBuffer(int i,int off,int size,long t,int flags){
            log("input",t,System.nanoTime());
            inner.queueInputBuffer(i,off,size,t,flags);
        }
        public void queueSecureInputBuffer(int i,int off,CryptoInfo info,long t,int flags){
            inner.queueSecureInputBuffer(i,off,info,t,flags);
        }
        public void releaseOutputBuffer(int i,boolean b){inner.releaseOutputBuffer(i,b);}
        public void releaseOutputBuffer(int i,long n){inner.releaseOutputBuffer(i,n);}
        public void flush(){inner.flush();}
        public void release(){inner.release();}
        public void setOnFrameRenderedListener(OnFrameRenderedListener l,android.os.Handler h){inner.setOnFrameRenderedListener(l,h);}
        public void setOutputSurface(android.view.Surface s){inner.setOutputSurface(s);}
        public void setParameters(android.os.Bundle b){inner.setParameters(b);}
        public void setVideoScalingMode(int m){inner.setVideoScalingMode(m);}
        public boolean needsReconfiguration(){return inner.needsReconfiguration();}
        public android.os.PersistableBundle getMetrics(){return inner.getMetrics();}
    }
}
