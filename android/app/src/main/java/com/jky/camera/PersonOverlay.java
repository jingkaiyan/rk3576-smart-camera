package com.jky.camera;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.os.SystemClock;
import android.view.View;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicReference;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** The video surface and this transparent view share the same fitted rectangle. */
final class PersonOverlay extends View {
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final float unit = getResources().getDisplayMetrics().density;
    private final AtomicReference<RectF[]> latest = new AtomicReference<>();
    private RectF[] visible = new RectF[0];
    private volatile Thread reader;
    private long until;
    private int drawn;
    private final Runnable expire = () -> {
        if (SystemClock.elapsedRealtime() >= until) clear();
    };

    PersonOverlay(Context context) {
        super(context);
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeWidth(1.8f*unit);
        stroke.setColor(0xff63f6ad);
    }

    void start(GatewayClient gateway) {
        if (reader != null) return;
        reader = new Thread(() -> receive(gateway), "person-overlay");
        reader.start();
    }

    void stop() {
        Thread previous = reader;
        reader = null;
        if (previous != null) previous.interrupt();
        latest.set(null);
        clear();
    }

    private void clear() {
        removeCallbacks(expire);
        visible = new RectF[0];
        invalidate();
    }

    private void receive(GatewayClient gateway) {
        Thread owner = Thread.currentThread();
        while (owner == reader) {
            HttpURLConnection c = null;
            try {
                c = gateway.connection("/api/people");
                c.setReadTimeout(2000);
                if (c.getResponseCode() == 401) return;
                try (BufferedReader in = new BufferedReader(new InputStreamReader(
                        c.getInputStream(), StandardCharsets.UTF_8))) {
                    String line;
                    long last = -1;
                    while (owner == reader && (line=in.readLine()) != null) {
                        JSONObject event = new JSONObject(line);
                        long frame = event.getLong("frame");
                        if (frame == last && frame >= 0 && event.optBoolean("ready")) continue;
                        last = frame;
                        JSONArray data = event.getJSONArray("people");
                        int n = event.getBoolean("ready") ? Math.min(32, data.length()) : 0;
                        RectF[] boxes = new RectF[n];
                        for (int i=0;i<n;i++) {
                            JSONArray b = data.getJSONArray(i);
                            float x=(float)b.getDouble(0), y=(float)b.getDouble(1);
                            boxes[i]=new RectF(x,y,x+(float)b.getDouble(2),y+(float)b.getDouble(3));
                        }
                        if (owner != reader) return;
                        if (latest.getAndSet(boxes) == null)
                            postOnAnimation(() -> applyLatest(owner));
                    }
                }
            } catch (IOException | JSONException unavailable) {
                // A metadata outage must not interrupt audio or video.
            } finally {
                if (c != null) c.disconnect();
            }
            try {Thread.sleep(900);} catch (InterruptedException stop) {return;}
        }
    }

    private void applyLatest(Thread owner) {
        if (owner != reader) return;
        RectF[] boxes = latest.getAndSet(null);
        if (boxes == null) return;
        visible = boxes;
        until = SystemClock.elapsedRealtime()+350;
        removeCallbacks(expire);
        postDelayed(expire,355);
        invalidate();
    }

    @Override protected void onDraw(Canvas canvas) {
        if (visible.length == 0 || SystemClock.elapsedRealtime() >= until) return;
        int w=getWidth(),h=getHeight();
        for (RectF b:visible) {
            canvas.drawRoundRect(b.left*w,b.top*h,b.right*w,b.bottom*h,4*unit,4*unit,stroke);
        }
        if ((drawn++ % 60)==0) android.util.Log.d("K7Overlay","draw="+drawn+" people="+visible.length+" view="+w+"x"+h);
    }
}
