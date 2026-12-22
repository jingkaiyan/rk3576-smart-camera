package com.jky.camera;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.text.InputType;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.*;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** A single-camera viewer. Media, recording and authentication have separate owners. */
public final class MainActivity extends Activity implements SurfaceHolder.Callback {
    private static final int INK = 0xff142743;
    private static final int MUTED = 0xff60728b;
    private static final int ACCENT = 0xff225ce7;
    private static final int CANVAS = 0xfff3f6fc;
    private static final int TINT = 0xffe6eeff;
    private int quality;
    private String cameraName;
    private final Button[] modes = new Button[3];
    private final ExecutorService requests = Executors.newSingleThreadExecutor();
    private LinearLayout root, content, navigation, livePanel;
    private FrameLayout videoFrame;
    private PersonOverlay people;
    private boolean showPeople;
    private SurfaceView surface;
    private TextView connection, detail, recordingLabel;
    private Button soundButton, recordButton;
    private LivePlayer session;
    private GatewayClient gateway;
    private EditText server, username, password;
    private boolean sound = true, recording, fullscreen, resumed;
    private int tab, generation, videoWidth = 1920, videoHeight = 1080;
    private String selection = "";
    private long lastUpgradeMs;
    private android.net.Network activeNetwork;
    private final android.net.ConnectivityManager.NetworkCallback networkChanges =
            new android.net.ConnectivityManager.NetworkCallback() {
        @Override public void onAvailable(android.net.Network network) {
            runOnUiThread(() -> {
                if (!resumed || network.equals(activeNetwork)) return;
                boolean changed = activeNetwork != null;
                activeNetwork = network;
                if (changed && tab == 0 && gateway != null) {
                    stopPreview();
                    startPreview();
                }
            });
        }
    };
    private String diagnostics = "尚未连接";
    private android.app.Dialog playback;
    private RecordingPlayer replay;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().setStatusBarColor(CANVAS);
        getWindow().setNavigationBarColor(Color.WHITE);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
        root = column();
        root.setBackgroundColor(CANVAS);
        setContentView(root);
        content = column();
        root.addView(content, new LinearLayout.LayoutParams(-1, 0, 1));
        navigation = row();
        navigation.setPadding(dp(12), dp(6), dp(12), dp(6));
        navigation.setBackgroundColor(Color.WHITE);
        root.addView(navigation);
        cameraName = getPreferences(MODE_PRIVATE).getString("deviceName","我的摄像头");
        showPeople = getPreferences(MODE_PRIVATE).getBoolean("showPeople",true);
        sound = getPreferences(MODE_PRIVATE).getBoolean("sound",true);
        showTab(0);
    }

    private void icon(TextView view, int image, int color, boolean above) {
        android.graphics.drawable.Drawable glyph = getDrawable(image).mutate();
        glyph.setTint(color);
        view.setCompoundDrawablesWithIntrinsicBounds(above ? null : glyph, above ? glyph : null, null, null);
        view.setCompoundDrawablePadding(dp(above ? 5 : 12));
    }

    private Button action(LinearLayout parent, String title, int glyph, int color, Runnable onTap) {
        Button item = button(title, false);
        item.setBackground(new android.graphics.drawable.RippleDrawable(
                android.content.res.ColorStateList.valueOf(TINT), null, round(Color.WHITE, 16)));
        item.setTextColor(color);
        item.setTextSize(12);
        item.setPadding(0,dp(5),0,dp(5));
        icon(item, glyph, color, true);
        item.setOnClickListener(v -> onTap.run());
        parent.addView(item, new LinearLayout.LayoutParams(0, dp(64), 1));
        return item;
    }

    private void navigation() {
        navigation.removeAllViews();
        String[] names = {"看家", "回看", "设备"};
        int[] icons = {R.drawable.ic_live, R.drawable.ic_film, R.drawable.ic_gear};
        for (int i = 0; i < names.length; i++) {
            final int destination = i;
            action(navigation,names[i],icons[i],tab == i ? ACCENT : MUTED, () -> {
                if (tab != destination) showTab(destination);
            }).setSelected(tab == i);
        }
    }

    private void showTab(int destination) {
        if(destination==1 && gateway!=null && gateway.lan!=null){message("录像回看需要登录服务器");return;}
        stopPreview();
        if (fullscreen) setFullscreen(false);
        tab = destination;
        releaseSurface();
        content.removeAllViews();
        navigation.setVisibility(gateway == null ? View.GONE : View.VISIBLE);
        if (gateway == null) { tab = 0; showLogin(); return; }
        navigation();
        if (tab == 0) showLive();
        else if (tab == 1) showRecordings();
        else showSettings();
    }

    private void heading(String title, String subtitle) {
        LinearLayout box = column();
        box.setPadding(dp(22), dp(22), dp(22), dp(18));
        TextView name = text(title, 26, INK);
        name.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
        box.addView(name);
        TextView caption = text(subtitle, 13, MUTED);
        caption.setPadding(0, dp(7), 0, 0);
        box.addView(caption);
        content.addView(box);
    }

    private void updateModes() {
        for (int i=0; i<modes.length; i++) {
            modes[i].setBackground(round(i==quality ? ACCENT : Color.TRANSPARENT, 12));
            modes[i].setTextColor(i==quality ? Color.WHITE : MUTED);
            modes[i].setSelected(i==quality);
        }
    }

    private void showLive() {
        LinearLayout header = row();
        header.setPadding(dp(20),dp(10),dp(14),dp(10));
        TextView name = text(cameraName,22,INK);
        name.setSingleLine();
        name.setTypeface(Typeface.DEFAULT,Typeface.BOLD);
        header.addView(name,new LinearLayout.LayoutParams(0,-2,1));
        Button retry = button("重连",false);
        retry.setOnClickListener(v -> {stopPreview(); startPreview(); refreshRecordingState();});
        header.addView(retry,dp(68),dp(44));
        content.addView(header);
        videoFrame = new FrameLayout(this) {
            @Override protected void onMeasure(int w,int h) {
                int height = fullscreen ? MeasureSpec.getSize(h) :
                    Math.min(MeasureSpec.getSize(w)*9/16, content.getHeight()>0 ? content.getHeight()/2 : MeasureSpec.getSize(h));
                super.onMeasure(w,MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY));
            }
        };
        videoFrame.setBackgroundColor(0xff08142a);
        content.addView(videoFrame,new LinearLayout.LayoutParams(-1,-2));
        surface = new SurfaceView(this);

        videoFrame.addView(surface, new FrameLayout.LayoutParams(-1,-1,Gravity.CENTER));
        people = new PersonOverlay(this);
        videoFrame.addView(people,new FrameLayout.LayoutParams(-1,-1,Gravity.CENTER));
        surface.getHolder().addCallback(this);
        videoFrame.addOnLayoutChangeListener((v,l,t,r,b,ol,ot,or,ob) -> fitVideo());
        surface.setOnClickListener(v -> setFullscreen(!fullscreen));
        connection = text("正在连接…",12,Color.WHITE);
        connection.setPadding(dp(11),dp(5),dp(11),dp(5));
        connection.setBackground(round(0xa009172b,14));
        FrameLayout.LayoutParams badge = new FrameLayout.LayoutParams(-2,-2,Gravity.TOP|Gravity.START);
        badge.setMargins(dp(12),dp(12),dp(12),0);
        videoFrame.addView(connection,badge);
        ScrollView scroll = new ScrollView(this);
        content.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));
        livePanel=column();
        scroll.addView(livePanel);
        livePanel.setPadding(dp(16),dp(18),dp(16),dp(20));
        LinearLayout bar=row();
        bar.setBackground(round(Color.WHITE,16));
        bar.setPadding(dp(4),dp(4),dp(4),dp(4));
        String[] names={"自动","高清","流畅"};
        for(int i=0;i<3;i++) {
            final int mode=i;
            modes[i]=control(bar,names[i],() -> {
                if(quality==mode) return;
                quality=mode;

                updateModes();
                if(session!=null && session.updatePolicy(mode==2?720:1080,mode==0)){
                    selection="";
                    lastUpgradeMs=0;
                    detail.setText(mode==0 ? "根据网络状况调整清晰度" :
                            mode==1 ? "优先保留画面细节" : "节省流量，优先保持流畅");
                    return;
                }
                stopPreview();
                startPreview();
            });
        }
        updateModes();
        livePanel.addView(bar);
        detail=text("",13,MUTED);
        detail.setPadding(dp(6),dp(10),0,dp(18));
        livePanel.addView(detail);
        LinearLayout controls=row();
        controls.setBackground(round(Color.WHITE,20));
        controls.setPadding(0,dp(15),0,dp(15));
        soundButton=action(controls,sound?"声音开":"已静音",sound?R.drawable.ic_sound:R.drawable.ic_mute,ACCENT,() -> {
            sound=!sound;
            getPreferences(MODE_PRIVATE).edit().putBoolean("sound",sound).apply();
            if(session!=null) session.setSound(sound);
            soundButton.setText(sound?"声音开":"已静音");
            icon(soundButton,sound?R.drawable.ic_sound:R.drawable.ic_mute,ACCENT,true);
        });
        action(controls,"截图",R.drawable.ic_shot,INK,() -> {
            if(session!=null) ScreenshotStore.capture(this,surface);
            else message("连接后可截图");
        });
        recordButton=action(controls,"录像",R.drawable.ic_record,0xffcf334f,this::toggleRecording);
        action(controls,"全屏",R.drawable.ic_expand,INK,() -> setFullscreen(true));
        livePanel.addView(controls);
        recordingLabel=text("查看录像",15,INK);
        icon(recordingLabel,R.drawable.ic_film,ACCENT,false);
        recordingLabel.setBackground(round(Color.WHITE,18));
        recordingLabel.setPadding(dp(16),dp(18),dp(12),dp(18));
        recordingLabel.setOnClickListener(v -> showTab(1));
        LinearLayout.LayoutParams space=new LinearLayout.LayoutParams(-1,-2);
        space.topMargin=dp(16);
        livePanel.addView(recordingLabel,space);
        refreshRecordingState();
    }

    private void startPreview() {
        selection="";
        lastUpgradeMs=0;
        startPreview(quality==2 ? 720 : 1080,20,0);
    }

    private void startPreview(int profile, int upgradeWait, int retries) {
        if (!resumed || tab != 0 || gateway == null || session != null
                || surface == null || !surface.getHolder().getSurface().isValid()) return;
        connection.setText("正在连接…");
        detail.setText(quality==0 ? "根据网络状况调整清晰度" :
                quality==1 ? "优先保留画面细节" : "节省流量，优先保持流畅");
        int current = ++generation;
        SrtSession.Listener listener = new SrtSession.Listener() {
            private void update(Runnable change) {
                runOnUiThread(() -> { if (generation == current && tab == 0) change.run(); });
            }
            @Override public void status(String message) { update(() -> connection.setText("连接暂时中断")); }
            @Override public void configured(int width, int height, String decoder) {
                update(() -> {
                    videoWidth = width; videoHeight = height;
                    diagnostics = width + " × " + height + "\n" + decoder;

                    fitVideo();
                });
            }
            @Override public void rendered(long firstFrameMs, int fps,String route) {
                update(() -> {
                    if (showPeople && gateway.lan==null) people.start(gateway);
                    connection.setText("● "+route+"  " + (videoHeight==2160 ? "4K" : videoHeight+"P")+" · "+fps+" fps");
                    connection.setTextColor(0xffc6f4de);
                    diagnostics = diagnostics.split("\n首帧")[0]
                            + "\n首帧解码：" + firstFrameMs + " ms   渲染输出：" + fps + " fps" + "\n" + "SRT · MPEG-TS · H.265 / AAC" + "\n" + selection;
                });
            }
        };
        preferVideoMode(profile>=1080);
        session = new SrtSession(this, gateway, surface, listener, profile, quality==0, upgradeWait,
                (desired, reason) -> runOnUiThread(() -> {
                    if (generation != current || tab != 0 || !resumed) return;
                    stopPreview();
                    selection = reason;
                    if (desired == -2) {
                        gateway=null;
                        message("登录已过期，请重新登录");
                        showTab(0);
                        return;
                    }
                    if (desired <= 0) {
                        connection.setText("连接中断，正在重试…");
                        int pending=generation;
                        connection.postDelayed(() -> {
                            if (generation == pending) startPreview(profile, upgradeWait, retries+1);
                        }, Math.min(5000,1000L*(1+retries)));
                    } else {
                        long now=android.os.SystemClock.elapsedRealtime();
                        boolean failedUpgrade = desired > 0 && desired < profile && lastUpgradeMs > 0
                                && now - lastUpgradeMs < 20000;
                        int wait = failedUpgrade ? Math.min(120, upgradeWait * 2) : desired > profile ? upgradeWait : 20;
                        lastUpgradeMs = desired > profile ? now : 0;
                        startPreview(desired, wait, 0);
                    }
                }));
        session.setSound(sound);
        session.start();
    }

    private void releaseSurface() {
        if (surface == null) return;
        surface.getHolder().removeCallback(this);

        surface = null;
    }

    private void preferVideoMode(boolean high) {
        if (android.os.Build.VERSION.SDK_INT<23) return;
        android.view.WindowManager.LayoutParams attrs=getWindow().getAttributes();
        int selected=0;
        if(high && surface!=null && surface.getDisplay()!=null){
            android.view.Display display=surface.getDisplay();
            android.view.Display.Mode current=display.getMode();
            for(android.view.Display.Mode mode:display.getSupportedModes()){
                if(mode.getPhysicalWidth()!=current.getPhysicalWidth() ||
                   mode.getPhysicalHeight()!=current.getPhysicalHeight()) continue;
                if(Math.abs(mode.getRefreshRate()-120f)<0.5f){selected=mode.getModeId();break;}
                if(Math.abs(mode.getRefreshRate()-60f)<0.5f)selected=mode.getModeId();
            }
        }
        if(attrs.preferredDisplayModeId!=selected){
            attrs.preferredDisplayModeId=selected;
            getWindow().setAttributes(attrs);
        }
    }

    private void stopPreview() {
        preferVideoMode(false);
        generation++;
        if (people != null) people.stop();
        if (session != null) { session.close(); session = null; }
    }

    private void fitVideo() {
        if (videoFrame == null || surface == null) return;
        int width = videoFrame.getWidth(), height = videoFrame.getHeight();
        if (width == 0 || height == 0) return;
        if ((long) width * videoHeight > (long) height * videoWidth) width = height * videoWidth / videoHeight;
        else height = width * videoHeight / videoWidth;
        surface.setLayoutParams(new FrameLayout.LayoutParams(width, height, Gravity.CENTER));
        people.setLayoutParams(new FrameLayout.LayoutParams(width,height,Gravity.CENTER));
    }

    private void setFullscreen(boolean enabled) {
        fullscreen = enabled;
        videoFrame.requestLayout();
        for (int i = 0; i < content.getChildCount(); i++) {
            View child = content.getChildAt(i);
            if (child != videoFrame) child.setVisibility(enabled ? View.GONE : View.VISIBLE);
        }
        navigation.setVisibility(enabled ? View.GONE : View.VISIBLE);
        getWindow().getDecorView().setSystemUiVisibility(enabled
                ? View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                : View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
    }

    private interface Action { JSONObject run() throws Exception; }
    private interface Result { void accept(JSONObject value) throws Exception; }
    private void request(Action action, Result success) {
        request(action, success, () -> {});
    }

    private void request(Action action, Result success, Runnable finished) {
        requests.execute(() -> {
            try {
                JSONObject result = action.run();
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    try { success.accept(result); }
                    catch (Exception error) { message("响应数据无法读取"); }
                    finally { finished.run(); }
                });
            } catch (Exception error) {
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    message(error.getMessage());
                    finished.run();
                });
            }
        });
    }

    private void refreshRecordingState() {
        GatewayClient client = gateway;
        if (client == null) return;
        if(client.lan!=null){
            recordButton.setEnabled(false);
            recordingLabel.setText("本地配对观看 · 录像回看需登录服务器");
            return;
        }
        request(() -> client.get("/api/recordings"), value -> {
            if (gateway != client) return;
            recording = value.getBoolean("active");
            if (tab == 0 && recordButton != null) {
                recordButton.setText(recording ? "停止" : "录像");
                recordingLabel.setText(recording ? "● 正在录像   ·   最长 10 分钟" : "查看录像   ·   共 " + value.getJSONArray("items").length() + " 段     ›");
            }
        });
    }

    private void toggleRecording() {
        GatewayClient client = gateway;
        if (client == null) { message("请先连接摄像头"); return; }
        String action = recording ? "stop" : "start";
        Button pending = recordButton;
        pending.setEnabled(false);
        request(() -> client.post("/api/recordings/" + action), value -> {
            recording = value.getBoolean("active");
            refreshRecordingState();
            message(recording ? "已开始服务器录像，离开此页面仍会继续" : "录像已保存");
        }, () -> pending.setEnabled(true));
    }

    private void showRecordings() {
        heading("录像回看", cameraName);
        LinearLayout toolbar = row();
        toolbar.setPadding(dp(20), 0, dp(20), dp(10));
        Button refresh = button("刷新列表", false);
        refresh.setOnClickListener(v -> showTab(1));
        toolbar.addView(refresh, new LinearLayout.LayoutParams(-1, dp(46)));
        content.addView(toolbar);
        ScrollView scroll = new ScrollView(this);
        LinearLayout list = column();
        list.setPadding(dp(20), 0, dp(20), dp(20));
        scroll.addView(list);
        content.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        if (gateway == null) { list.addView(text("请先在「设置」中连接摄像头", 15, MUTED)); return; }
        list.addView(text("正在读取录像…", 14, MUTED));
        GatewayClient client = gateway;
        if(client.lan!=null){
            recordButton.setEnabled(false);
            recordingLabel.setText("本地配对观看 · 录像回看需登录服务器");
            return;
        }
        request(() -> client.get("/api/recordings"), value -> {
            if (tab != 1 || gateway != client) return;
            list.removeAllViews();
            recording = value.getBoolean("active");
            if (recording) list.addView(text("● 正在录像，请先结束后再回放", 14, ACCENT));
            JSONArray items = value.getJSONArray("items");
            if (items.length() == 0) list.addView(text("还没有录像\n在看家页面点击「录像」即可开始", 15, MUTED));
            for (int i = 0; i < items.length(); i++) {
                JSONObject item = items.getJSONObject(i);
                String id = item.getString("id");
                boolean active = item.getBoolean("recording");
                LinearLayout card = column();
                card.setPadding(dp(16), dp(16), dp(16), dp(12));
                card.setBackground(round(Color.WHITE, 16));
                String date = item.getString("created").replaceFirst(
                        "([0-9]{4})([0-9]{2})([0-9]{2}) ([0-9]{2})([0-9]{2})([0-9]{2})","$1年$2月$3日    $4:$5:$6");
                TextView title=text(date,15,INK);
                icon(title,R.drawable.ic_film,ACCENT,false);
                card.addView(title);
                card.addView(text(String.format(java.util.Locale.ROOT, "%.1f MB · %s",
                        item.getLong("size") / 1048576.0, active ? "录制中" : "音视频录像"), 12, MUTED));
                LinearLayout actions = row();
                Button play = control(actions, "播放", () -> playRecording(client, id, item.optLong("size")));
                play.setEnabled(!active);
                Button delete = control(actions, "删除", () -> new AlertDialog.Builder(this)
                        .setTitle("删除这段录像？").setMessage("将删除服务器中的文件，无法撤销。")
                        .setNegativeButton("取消", null).setPositiveButton("删除", (dialog, which) ->
                            request(() -> client.post("/api/recordings/" + id + "/delete"), result -> {
                                if (tab == 1) showTab(1);
                            })).show());
                delete.setTextColor(0xffc53546);
                delete.setEnabled(!active);
                card.addView(actions);
                LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, -2);
                layout.topMargin = dp(12);
                list.addView(card, layout);
            }
        });
    }

    private void playRecording(GatewayClient client, String id, long size) {
        playback = new android.app.Dialog(this, android.R.style.Theme_Material_NoActionBar);
        RecordingPlayer player = new RecordingPlayer(this,client,id,size,playback::dismiss);
        replay = player;
        playback.setContentView(player);
        playback.setOnDismissListener(d -> {
            player.close();
            if (replay==player) {replay=null; playback=null;}
        });
        playback.show();
        playback.getWindow().setLayout(-1,-1);
    }

    private void showSettings() {
        heading("设备",cameraName);
        ScrollView scroll = new ScrollView(this);
        LinearLayout menu = column();
        menu.setPadding(dp(20),0,dp(20),dp(20));
        scroll.addView(menu);
        content.addView(scroll);
        Button rename=button("修改摄像头名称",false);
        rename.setOnClickListener(v -> {
            EditText entry=field("名称",InputType.TYPE_CLASS_TEXT);
            entry.setText(cameraName);
            entry.setFilters(new android.text.InputFilter[]{new android.text.InputFilter.LengthFilter(12)});
            new AlertDialog.Builder(this).setTitle("在此手机上显示为").setView(entry)
                .setNegativeButton("取消",null).setPositiveButton("保存",(dialog,which) -> {
                    String name=entry.getText().toString().trim();
                    if(name.isEmpty()) return;
                    cameraName=name;
                    getPreferences(MODE_PRIVATE).edit().putString("deviceName",name).apply();
                    showTab(2);
                }).show();
        });
        menu.addView(rename);
        Switch display = new Switch(this);
        display.setText("显示人形框");
        display.setTextColor(INK);
        display.setChecked(showPeople);
        display.setBackground(round(Color.WHITE,14));
        display.setPadding(dp(18),0,dp(18),0);
        display.setOnCheckedChangeListener((v,checked) -> {
            showPeople=checked;
            getPreferences(MODE_PRIVATE).edit().putBoolean("showPeople",checked).apply();
        });
        LinearLayout.LayoutParams displayRow = new LinearLayout.LayoutParams(-1,dp(56));
        displayRow.bottomMargin=dp(10);
        menu.addView(display,displayRow);
        Button network=button("连接诊断",false);
        network.setOnClickListener(v -> {
            new AlertDialog.Builder(this).setTitle("连接诊断")
                .setMessage("上次播放\n"+diagnostics+"\n\n视频由设备编码，通过 SRT 传输。跨网络请保持 Tailscale 连接。")
                .setPositiveButton("关闭",null).show();
        });
        menu.addView(network);
        if(gateway.lan==null){
            Button bind=button("授权本机离线观看 24 小时",false);
            GatewayClient owner=gateway;
            bind.setOnClickListener(v->{
                bind.setEnabled(false);
                request(()->{
                    grantLocal(owner);
                    return new JSONObject();
                },result->message("已授权，断网时可在登录页点局域网观看"),()->bind.setEnabled(true));
            });
            menu.addView(bind);
            menu.addView(new FirmwarePanel(this,gateway.origin));
        }
        else{
            display.setVisibility(View.GONE);
            Button forget=button("忘记本地设备",false);
            forget.setOnClickListener(v->{
                getPreferences(MODE_PRIVATE).edit().remove("lanBoard").apply();
    
                gateway=null;showTab(0);
            });
            menu.addView(forget);
        }
        Button logout=button("退出登录",false);
        logout.setTextColor(0xffc53546);
        logout.setOnClickListener(v -> {
            GatewayClient client=gateway;
            gateway=null;
            quality=0;
            recording=false;
            diagnostics="尚未连接";
            request(() -> { client.logout(); return new JSONObject(); }, value -> {});
            showTab(0);
        });
        menu.addView(logout);
        for(Button item : new Button[]{rename,network,logout}) {
            item.setBackground(round(Color.WHITE,14));
            LinearLayout.LayoutParams lp=new LinearLayout.LayoutParams(-1,dp(56));
            lp.bottomMargin=dp(10);
            item.setLayoutParams(lp);
        }
        TextView note=text("人形框需在摄像头上开启人形检测，仅直播时显示。截图保存在手机相册。录像存放在服务器，离开直播后仍继续录制，单次最长 10 分钟。\n\nRK3576 Camera   "+BuildConfig.VERSION_NAME,13,MUTED);
        note.setLineSpacing(dp(5),1);
        menu.addView(note);
    }

    private void showLogin() {
        ScrollView scroll = new ScrollView(this);
        LinearLayout fields = column();
        fields.setPadding(dp(22), 0, dp(22), dp(22));
        scroll.addView(fields);
        content.addView(scroll);
        fields.setPadding(dp(26),dp(64),dp(26),dp(24));
        ImageView mark=new ImageView(this);
        mark.setImageResource(R.drawable.ic_live);
        mark.setColorFilter(Color.WHITE);
        mark.setPadding(dp(14),dp(14),dp(14),dp(14));
        mark.setBackground(round(ACCENT,20));
        fields.addView(mark,dp(60),dp(60));
        TextView welcome=text("欢迎回来",30,INK);
        welcome.setTypeface(Typeface.DEFAULT,Typeface.BOLD);
        welcome.setPadding(0,dp(28),0,dp(8));
        fields.addView(welcome);
        TextView hint=text("登录后查看实时画面和历史录像",15,MUTED);
        hint.setPadding(0,0,0,dp(32));
        fields.addView(hint);
        server = field("服务器 HTTPS 地址", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        String saved = getPreferences(MODE_PRIVATE).getString("server","");
        if (saved.isEmpty() || saved.equals("https://revealed-dos-bush-acoustic.trycloudflare.com"))
            saved = BuildConfig.GATEWAY;
        server.setText(saved);
        username = field("账号", InputType.TYPE_CLASS_TEXT);
        username.setText(getPreferences(MODE_PRIVATE).getString("username", ""));
        password = field("密码", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        icon(username,R.drawable.ic_me,MUTED,false);
        icon(password,R.drawable.ic_lock,MUTED,false);
        server.setVisibility(saved.isEmpty()?View.VISIBLE:View.GONE);
        for (EditText input : new EditText[]{username, password, server}) {
            LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(-1, dp(54));
            layout.bottomMargin = dp(14);
            fields.addView(input, layout);
        }
        CheckBox remember=new CheckBox(this);
        remember.setText("允许本机在局域网离线观看 24 小时");
        remember.setTextColor(INK);
        fields.addView(remember);
        Button connect = button("登录并查看", true);
        fields.addView(connect, new LinearLayout.LayoutParams(-1, dp(50)));
        connect.setOnClickListener(v -> {
            final GatewayClient client;
            try { client = new GatewayClient(server.getText().toString()); }
            catch (IllegalArgumentException error) { message(error.getMessage()); return; }
            String user = username.getText().toString().trim();
            String secret = password.getText().toString();
            if(user.isEmpty() || secret.isEmpty()){message("请输入账号和密码");return;}
            boolean bind=remember.isChecked();
            connect.setText("正在登录…");
            connect.setEnabled(false);
            request(() -> {
                client.login(user, secret);
                JSONObject status=client.get("/api/status");
                if(bind){
                    try{
                        grantLocal(client);
                        status.put("boundHere",true);
                    }catch(Exception unavailable){status.put("boundHere",false);}
                }
                return status;
            }, result -> {
                if(bind)message(result.optBoolean("boundHere")?"本机已获得 24 小时局域网观看权限":"已登录，离线授权未成功，请检查局域网与设备设置");
                gateway = client;
                password.setText("");
                getPreferences(MODE_PRIVATE).edit().putString("server", client.origin).putString("username", user).apply();
                ((android.view.inputmethod.InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE))
                        .hideSoftInputFromWindow(connect.getWindowToken(), 0);
                showTab(0);
            }, () -> {connect.setEnabled(true);connect.setText("登录并查看");});
        });
        Button edit=button("连接地址",false);
        edit.setBackgroundColor(Color.TRANSPARENT);
        edit.setOnClickListener(v -> server.setVisibility(server.getVisibility()==View.VISIBLE?View.GONE:View.VISIBLE));
        fields.addView(edit);
        Button local=button(getPreferences(MODE_PRIVATE).contains("lanBoard")?"局域网观看":"无网络？通过管理员配对",false);
        fields.addView(local);
        local.setOnClickListener(v->{
            String savedPin=getPreferences(MODE_PRIVATE).getString("lanBoard","");
            local.setEnabled(false);
            LanViewer[] found=new LanViewer[1];
            request(()->{
                found[0]=LanViewer.discover(this,savedPin);
                return new JSONObject();
            },value->{
                if(gateway!=null)return;
                LanViewer viewer=found[0];
                if(savedPin.isEmpty()){
                    TextView pins=text("请让设备管理员核对并授权。无需使用手机指纹识别。\n\n设备\n"+viewer.board+"\n\n手机\n"+viewer.phone,14,INK);
                    pins.setPadding(dp(24),dp(12),dp(24),dp(8));
                    pins.setTextIsSelectable(true);
                    new AlertDialog.Builder(this).setTitle("首次配对").setView(pins)
                        .setNegativeButton("取消",null).setPositiveButton("已获授权，连接",(d,w)->joinLan(viewer)).show();
                }else joinLan(viewer);
            },()->local.setEnabled(true));
        });
        if(getPreferences(MODE_PRIVATE).contains("lanBoard")){
            Button reset=button("重新配对",false);
            reset.setOnClickListener(v->new AlertDialog.Builder(this).setTitle("忘记当前设备？")
                .setMessage("下次局域网观看需重新核对指纹。板端可单独撤销手机授权。")
                .setPositiveButton("忘记",(d,w)->{
                    getPreferences(MODE_PRIVATE).edit().remove("lanBoard").apply();
                    showTab(0);
                }).setNegativeButton("取消",null).show());
            fields.addView(reset);
        }
    }

    private void grantLocal(GatewayClient client) throws Exception {
        LanViewer viewer=LanViewer.discover(this,"");
        String authenticated=client.bind(viewer.phone);
        if(!authenticated.equals(viewer.board))throw new java.io.IOException("局域网设备与登录设备不同");
        viewer.call("check");
        getPreferences(MODE_PRIVATE).edit().putString("lanBoard",authenticated).apply();
    }

    private void joinLan(LanViewer viewer){
        request(()->viewer.call("check"),result->{
            if(gateway!=null)return;
            getPreferences(MODE_PRIVATE).edit().putString("lanBoard",viewer.board).apply();
            gateway=new GatewayClient("https://local.invalid");
            gateway.lan=viewer;
            showTab(0);
        });
    }

    private LinearLayout column() { LinearLayout view = new LinearLayout(this); view.setOrientation(LinearLayout.VERTICAL); return view; }
    private LinearLayout row() { LinearLayout view = new LinearLayout(this); view.setGravity(Gravity.CENTER_VERTICAL); return view; }
    private TextView text(String value, int size, int color) {
        TextView view = new TextView(this); view.setText(value); view.setTextSize(size); view.setTextColor(color); return view;
    }
    private GradientDrawable round(int color, int radius) {
        GradientDrawable background = new GradientDrawable();
        background.setColor(color); background.setCornerRadius(dp(radius)); return background;
    }
    private Button button(String title, boolean primary) {
        Button button = new Button(this);
        button.setText(title); button.setAllCaps(false); button.setTextSize(14);
        button.setTextColor(primary ? Color.WHITE : ACCENT);
        button.setBackground(round(primary ? ACCENT : TINT, 12));
        button.setStateListAnimator(null);
        return button;
    }
    private Button control(LinearLayout row, String title, Runnable action) {
        Button button = button(title, false);
        LinearLayout.LayoutParams layout = new LinearLayout.LayoutParams(0, dp(50), 1);
        layout.setMargins(dp(3), 0, dp(3), 0);
        row.addView(button, layout);
        button.setOnClickListener(v -> action.run());
        return button;
    }
    private EditText field(String hint, int type) {
        EditText edit = new EditText(this); edit.setSingleLine(); edit.setHint(hint); edit.setInputType(type);
        edit.setTextColor(INK); edit.setHintTextColor(MUTED); edit.setTextSize(15);
        edit.setPadding(dp(14), 0, dp(14), 0); edit.setBackground(round(Color.WHITE, 12)); return edit;
    }
    private int dp(int value) { return Math.round(value * getResources().getDisplayMetrics().density); }
    private void message(String value) { Toast.makeText(this, value == null ? "操作失败，请重试" : value, Toast.LENGTH_LONG).show(); }

    @Override public void surfaceCreated(SurfaceHolder holder) { if (surface != null && holder == surface.getHolder()) startPreview(); }
    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) { }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { if (surface != null && holder == surface.getHolder()) stopPreview(); }
    @Override protected void onResume() {
        super.onResume(); resumed = true;
        android.net.ConnectivityManager manager = getSystemService(android.net.ConnectivityManager.class);
        activeNetwork = manager.getActiveNetwork();
        manager.registerDefaultNetworkCallback(networkChanges); getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        startPreview();
        if (tab == 0) refreshRecordingState();
    }
    @Override protected void onPause() {
        resumed = false;
        getSystemService(android.net.ConnectivityManager.class).unregisterNetworkCallback(networkChanges);
        stopPreview(); if (replay != null) replay.pause();
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); super.onPause();
    }
    @Override public void onBackPressed() {
        if (fullscreen) setFullscreen(false);
        else if (tab != 0) showTab(0);
        else super.onBackPressed();
    }
    @Override public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(code, permissions, results);
        if (code == ScreenshotStore.PERMISSION && results.length > 0 && results[0] == 0) ScreenshotStore.capture(this, surface);
    }
    @Override protected void onDestroy() { if (playback!=null) playback.dismiss(); stopPreview(); releaseSurface(); requests.shutdownNow(); super.onDestroy(); }
}
