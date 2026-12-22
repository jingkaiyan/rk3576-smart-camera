package com.jky.camera;

import android.app.Activity;
import android.app.AlertDialog;
import android.widget.Button;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.LinearLayout;
import android.view.View;
import android.os.Handler;
import android.os.Looper;
import org.json.JSONObject;
import java.net.URL;
import java.net.HttpURLConnection;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;

final class FirmwarePanel extends LinearLayout {
    private final Activity activity;
    private final String origin;
    private final Handler ui=new Handler(Looper.getMainLooper());
    private final TextView title,detail;
    private final ProgressBar progress;
    private final Button action;
    private boolean running;
    private final Runnable poll=()->load("status");

    FirmwarePanel(Activity context,String address) {
        super(context);
        origin=address;
        activity=context;
        setOrientation(VERTICAL);
        int p=(int)(16*getResources().getDisplayMetrics().density);
        setPadding(p,p,p,p);
        setBackgroundColor(0xffffffff);
        title=new TextView(context);
        title.setTextSize(17);
        title.setTextColor(0xff163343);
        title.setText("设备固件");
        addView(title);
        detail=new TextView(context);
        detail.setTextSize(14);
        detail.setTextColor(0xff455d69);
        detail.setPadding(0,p/2,0,p/2);
        addView(detail);
        progress=new ProgressBar(context,null,android.R.attr.progressBarStyleHorizontal);
        progress.setVisibility(GONE);
        addView(progress);
        action=new Button(context);
        action.setText("检查更新");
        action.setOnClickListener(v->load("check"));
        addView(action);
    }

    @Override protected void onAttachedToWindow(){
        super.onAttachedToWindow();
        load("status");
    }
    @Override protected void onDetachedFromWindow(){
        ui.removeCallbacks(poll);
        super.onDetachedFromWindow();
    }

    private JSONObject request(String path)throws Exception {
        URL base=new URL(origin);
        if(!base.getHost().endsWith(".ts.net"))throw new IllegalArgumentException();
        HttpURLConnection c=(HttpURLConnection)new URL("https",base.getHost(),8443,"/"+path).openConnection();
        try{
            c.setConnectTimeout(6000);
            c.setReadTimeout(18000);
            c.setInstanceFollowRedirects(false);
            c.setRequestMethod("POST");
            c.setRequestProperty("X-K7-Update","1");
            int code=c.getResponseCode();
            if(code==403)return new JSONObject().put("phase","denied");
            if(code==409)return new JSONObject().put("phase","changed");
            if(code!=200)throw new java.io.IOException();
            try(BufferedReader reader=new BufferedReader(new InputStreamReader(c.getInputStream(),StandardCharsets.UTF_8))){
                return new JSONObject(reader.readLine());
            }
        } finally { c.disconnect(); }
    }

    private void load(String path){
        ui.removeCallbacks(poll);
        action.setEnabled(false);
        if(path.equals("check"))detail.setText("正在检查可用版本…");
        if(path.startsWith("install/"))running=true;
        new Thread(()->{
            JSONObject result=null;
            try{result=request(path);}catch(Exception ignored){}
            final JSONObject data=result;
            ui.post(()->{if(isAttachedToWindow())render(data);});
        },"firmware-status").start();
    }

    private void render(JSONObject data){
        String state=data==null?"offline":data.optString("phase");
        String version=data==null?"":data.optString("version");
        if(!version.isEmpty())title.setText("设备固件  ·  "+version);
        String message;
        int percent=data==null?0:data.optInt("progress");
        action.setText("检查更新");
        action.setOnClickListener(v->load("check"));
        boolean waiting=running;
        running=false;
        switch(state){
            case "available":
                String target=data.optString("next");
                String hash=data.optString("sha");
                message="新版本 "+target+"  ·  "+((data.optLong("size")+1048575)/1048576)+" MiB";
                action.setText("更新到 "+target);
                action.setOnClickListener(v->new AlertDialog.Builder(activity)
                    .setTitle("将设备更新到 "+target+"？")
                    .setMessage("摄像头将自行下载并重启，直播会短暂中断。请保持供电。退出应用不影响升级。")
                    .setNegativeButton("取消",null)
                    .setPositiveButton("确认升级",(d,w)->load("install/"+hash)).show());
                break;
            case "current": message="已是当前通道最新版本";break;
            case "idle": message="设备将自动校验升级包";break;
            case "confirmed":message="更新成功，设备已重新上线";break;
            case "downloading":running=true;message="正在下载并校验";break;
            case "installing":running=true;message="正在写入备用系统，请勿断电";break;
            case "rebooting":running=true;message="设备正在重启";break;
            case "validating":running=true;message="正在检查摄像头和音频";break;
            case "changed":message="任务状态已更新，正在重新读取";running=true;break;
            case "denied":message="仅设备所属的私网账号可以升级";break;
            case "failed":
                switch(data.optString("reason")){
                    case "rollback":message="新版本未确认，已恢复旧系统";break;
                    case "check":message="版本服务不可用或清单校验未通过";break;
                    case "download":message="下载或签名验证失败，请检查网络后重试";break;
                    case "install":message="写入或回读检查失败，保留当前系统";break;
                    case "changed":message="发布内容已改变，请重新检查";break;
                    default:message="升级中断，请重新检查设备状态";
                }break;
            default:
                running=waiting;
                message=waiting?"等待设备重新上线…":"暂时无法连接，请检查 Tailscale 和设备电源";
                action.setText("重新连接");
                action.setOnClickListener(v->load("status"));
        }
        detail.setText(message);
        progress.setVisibility(running?VISIBLE:GONE);
        progress.setIndeterminate(data==null);
        progress.setProgress(percent);
        action.setVisibility(running?GONE:VISIBLE);
        action.setEnabled(!running);
        if(running)ui.postDelayed(poll,2500);
    }
}
