package com.jky.camera;

import org.json.JSONException;
import org.json.JSONObject;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpCookie;
import java.net.HttpURLConnection;
import java.net.URI;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

final class GatewayClient {
    // One auxiliary encoder is shared by all SRS viewers of this camera.
    private int busyHeight;
    private long retryProfileAt;

    void profileBusy(int height) {
        busyHeight = height;
        retryProfileAt = android.os.SystemClock.elapsedRealtime() + 60000;
    }

    boolean canSubscribe(int height) {
        return height != busyHeight || android.os.SystemClock.elapsedRealtime() >= retryProfileAt;
    }

    static final class LoginRequired extends IOException {
        LoginRequired(String message) { super(message); }
    }

    LanViewer lan;
    volatile String report="";
    volatile long reportTime;
    private String feedback(){
        return android.os.SystemClock.elapsedRealtime()-reportTime<2500?report:"";
    }
    final String origin;
    private volatile String cookie, localGrant;

    GatewayClient(String address) {
        URI uri = URI.create(address.trim());
        if (!"https".equalsIgnoreCase(uri.getScheme()) || uri.getHost() == null
                || uri.getUserInfo() != null) {
            throw new IllegalArgumentException("请输入有效的 HTTPS 服务器地址");
        }
        origin = uri.getScheme() + "://" + uri.getRawAuthority();
    }

    HttpURLConnection connection(String path) throws IOException {
        if(lan!=null)throw new IOException("请登录服务器");
        HttpURLConnection connection = (HttpURLConnection) new URL(origin + path).openConnection();
        connection.setConnectTimeout(6000);
        connection.setReadTimeout(6000);
        connection.setInstanceFollowRedirects(false);
        connection.setUseCaches(false);
        for (Map.Entry<String, String> header : headers().entrySet()) {
            connection.setRequestProperty(header.getKey(), header.getValue());
        }
        return connection;
    }

    Map<String, String> headers() {
        Map<String, String> headers = new HashMap<>();
        headers.put("Accept-Encoding", "identity");
        headers.put("ngrok-skip-browser-warning", "true");
        if (cookie != null) headers.put("Cookie", cookie);
        return headers;
    }

    void login(String username, String password) throws IOException {
        try {
            JSONObject body = new JSONObject();
            body.put("username", username);
            body.put("password", password);
            request("POST", "/api/login", body, true);
        } catch (JSONException error) {
            throw new IOException("无法生成登录请求", error);
        }
    }

    JSONObject get(String path) throws IOException {
        return request("GET", path, null, false);
    }

    JSONObject post(String path) throws IOException {
        return request("POST", path, new JSONObject(), false);
    }

    JSONObject post(String path, JSONObject body) throws IOException {
        return request("POST", path, body, false);
    }

    private JSONObject request(String method, String path, JSONObject body, boolean login) throws IOException {
        return request(method,path,body,login,"");
    }
    private JSONObject request(String method,String path,JSONObject body,boolean login,String proof) throws IOException {
        return request(method,path,body,login,proof,false);
    }

    void probeWatchGateway() throws IOException {
        request("GET","/api/status",null,false,"",true);
    }

    private JSONObject request(String method,String path,JSONObject body,boolean login,String proof,boolean probe) throws IOException {
        HttpURLConnection connection = connection(path);
        // Bound control stalls on the single renewal worker. Keep login and recording timeouts.
        if(probe || path.startsWith("/api/srt/keep/") ||
                (path.startsWith("/api/srt/open/") && !proof.isEmpty())){
            connection.setConnectTimeout(1200);
            connection.setReadTimeout(1500);
        }
        try {
            if(path.startsWith("/k7-local/")){
                connection.setRequestProperty("Authorization","Bearer "+localGrant);
                connection.setRequestProperty("Connection","close");
                if(!proof.isEmpty())connection.setRequestProperty(path.equals("/k7-local/bind")?"X-K7-Phone":"X-K7-Resume",proof);
            }
            if(path.startsWith("/api/srt/open/") && !proof.isEmpty())
                connection.setRequestProperty("X-K7-Ticket",proof);
            if(path.startsWith("/api/srt/keep/") || path.startsWith("/k7-local/"))
                connection.setRequestProperty("X-K7-Feedback",feedback());
            connection.setRequestMethod(method);
            if (body != null) {
                byte[] bytes = body.toString().getBytes(StandardCharsets.UTF_8);
                connection.setRequestProperty("Content-Type", "application/json");
                connection.setDoOutput(true);
                connection.setFixedLengthStreamingMode(bytes.length);
                try (java.io.OutputStream output = connection.getOutputStream()) {
                    output.write(bytes);
                }
            }
            int code = connection.getResponseCode();
            if(code==421 && path.startsWith("/k7-local/") && !probe){
                connection.disconnect();
                return request(method,path,body,login,proof,true);
            }
            if(path.startsWith("/api/srt/") && (code<0 || code>=500))throw new java.net.ConnectException("观看服务不可达");
            if(code==404 && path.startsWith("/api/srt/keep/"))throw new java.io.FileNotFoundException("观看租约失效");
            if (code == 401) throw new LoginRequired(login ? "账号或密码错误" : "登录已过期，请重新连接");
            InputStream input = code >= 400 ? connection.getErrorStream() : connection.getInputStream();
            ByteArrayOutputStream output = new ByteArrayOutputStream();
            if (input != null) {
                byte[] buffer = new byte[4096];
                int read;
                while ((read = input.read(buffer)) != -1) {
                    if (output.size() + read > 128 * 1024) throw new IOException("服务器响应过长");
                    output.write(buffer, 0, read);
                }
            }
            String text = new String(output.toByteArray(), StandardCharsets.UTF_8);
            JSONObject response = text.isEmpty() ? new JSONObject() : new JSONObject(text);
            if (code >= 400) throw new IOException(response.optString("detail", "服务器返回 HTTP " + code));
            if (login) {
                localGrant=response.optString("local_grant","");
                cookie = null;
                for (Map.Entry<String, List<String>> header : connection.getHeaderFields().entrySet()) {
                    if (!"Set-Cookie".equalsIgnoreCase(header.getKey())) continue;
                    for (String value : header.getValue()) {
                        for (HttpCookie parsed : HttpCookie.parse(value)) {
                            if ("k7_view".equals(parsed.getName())) cookie = parsed.getName() + "=" + parsed.getValue();
                        }
                    }
                }
                if (cookie == null) throw new IOException("服务器未返回观看会话");
            }
            return response;
        } catch (JSONException error) {
            throw new IOException("服务器响应格式错误", error);
        } finally {
            connection.disconnect();
        }
    }

    String bind(String phone) throws IOException {
        if(localGrant==null || localGrant.isEmpty())throw new IOException("设备不支持离线授权");
        return request("POST","/k7-local/bind",null,false,phone).optString("board");
    }

    JSONObject resume(int height,String previous) throws IOException {
        return request("POST","/api/srt/open/"+height+"?v=2",new JSONObject(),false,previous);
    }
    JSONObject local(int height) throws IOException { return local(height,""); }
    JSONObject local(int height,String key) throws IOException {
        if(lan!=null)return lan.call(height+" "+feedback());
        String grant=localGrant;
        if(grant==null || grant.isEmpty() || cookie==null)throw new IOException("缺少本地授权");
        StringBuilder proof=new StringBuilder();
        if(key.length()==48)try{
            byte[] hash=java.security.MessageDigest.getInstance("SHA-256").digest(key.getBytes(StandardCharsets.US_ASCII));
            for(byte b:hash)proof.append(Integer.toHexString(256+(b&255)).substring(1));
        }catch(java.security.NoSuchAlgorithmException e){throw new IOException(e);}
        return request("GET","/k7-local/"+height,null,false,proof.toString());
    }

    void logout() throws IOException {
        try {
            if(lan==null)post("/api/logout");
        } finally {
            cookie = localGrant = null;
        }
    }
}
