package com.jky.camera;

import android.content.Context;
import android.net.*;
import android.security.keystore.*;
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.security.*;
import java.security.cert.X509Certificate;
import java.security.cert.CertificateException;
import javax.net.ssl.*;
import org.json.JSONObject;

/** Discovery never grants access. The board operator and phone approve each other's SHA-256 pins. */
final class LanViewer {
    private static final String ALIAS="k7-local-viewer-v2";

    private final InetAddress host;
    private final SSLContext tls;
    final String board, phone;
    static final int PORT=28879;

    private static String pin(X509Certificate cert) throws GeneralSecurityException {
        byte[] digest=MessageDigest.getInstance("SHA-256").digest(cert.getEncoded());
        StringBuilder value=new StringBuilder();
        for(byte b:digest)value.append(Integer.toHexString(256+(b&255)).substring(1));
        return value.toString();
    }
    static LanViewer discover(Context context,String expected) throws Exception {
        boolean different=false;
        ConnectivityManager cm=context.getSystemService(ConnectivityManager.class);
        for(Network n:cm.getAllNetworks()){
            NetworkCapabilities cap=cm.getNetworkCapabilities(n);
            if(cap==null || !cap.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ||
                !cap.hasCapability(NetworkCapabilities.NET_CAPABILITY_NOT_VPN))continue;
            LinkProperties props=cm.getLinkProperties(n);
            if(props==null)continue;
            NetworkInterface nic=NetworkInterface.getByName(props.getInterfaceName());
            if(nic==null)continue;
            try(DatagramSocket socket=new DatagramSocket()){
                // The system may restrict explicit network binding when a VPN is active.
                socket.setBroadcast(true);
                byte[] probe=("K7-LAN1 "+"00000000000000000000000000000000"+
                                         "00000000000000000000000000000000").getBytes(StandardCharsets.US_ASCII);
                // A discovered service is only an address hint; request the same public
                // identity as the legacy discovery path and keep the existing TLS check.
                InetAddress dns=G4DnsSd.hint(context,nic);
                for(int attempt=(dns==null?0:-1);attempt<3;attempt++){
                    if(attempt<0)socket.send(new DatagramPacket(probe,probe.length,dns,PORT));
                    else for(InterfaceAddress a:nic.getInterfaceAddresses()){
                        if(a.getBroadcast()!=null)socket.send(new DatagramPacket(probe,probe.length,a.getBroadcast(),PORT));
                    }
                    long until=android.os.SystemClock.elapsedRealtime()+700;
                    while(android.os.SystemClock.elapsedRealtime()<until){
                        socket.setSoTimeout(300);
                        DatagramPacket p=new DatagramPacket(new byte[96],96);
                        try{socket.receive(p);}catch(SocketTimeoutException timeout){continue;}
                        String s=new String(p.getData(),0,p.getLength(),StandardCharsets.US_ASCII);
                        if((attempt<0 && !dns.equals(p.getAddress())) || p.getPort()!=PORT || !s.matches("K7-LAN1 [0-9a-f]{64}"))continue;
                        if(!expected.isEmpty() && !expected.equals(s.substring(8))){different=true;continue;}
                        return new LanViewer(n,p.getAddress(),s.substring(8));
                    }
                }
            }
        }
        if(different)throw new IOException("发现了其他设备，但未找到已绑定的摄像头。更换设备后请先核对身份，再重新配对。");
        throw new IOException("未发现摄像头，请确认手机与设备在同一 Wi-Fi 且允许局域网通信");
    }
    private LanViewer(Network n,InetAddress address,String serverPin) throws Exception {
        host=address;board=serverPin;
        KeyStore keys=KeyStore.getInstance("AndroidKeyStore");
        keys.load(null);
        if(!keys.containsAlias(ALIAS)){
            KeyPairGenerator gen=KeyPairGenerator.getInstance("EC","AndroidKeyStore");
            gen.initialize(new KeyGenParameterSpec.Builder(ALIAS,KeyProperties.PURPOSE_SIGN|KeyProperties.PURPOSE_VERIFY)
                .setAlgorithmParameterSpec(new java.security.spec.ECGenParameterSpec("secp256r1"))
                .setDigests(KeyProperties.DIGEST_NONE,KeyProperties.DIGEST_SHA256,KeyProperties.DIGEST_SHA384,KeyProperties.DIGEST_SHA512).build());
            gen.generateKeyPair();
        }
        X509Certificate cert=(X509Certificate)keys.getCertificate(ALIAS);
        PrivateKey key=(PrivateKey)keys.getKey(ALIAS,null);
        phone=pin(cert);
        X509KeyManager client=new X509KeyManager(){
            public String[] getClientAliases(String t,Principal[] names){return new String[]{ALIAS};}
            public String chooseClientAlias(String[] t,Principal[] names,Socket socket){return ALIAS;}
            public String[] getServerAliases(String t,Principal[] names){return null;}
            public String chooseServerAlias(String t,Principal[] names,Socket socket){return null;}
            public X509Certificate[] getCertificateChain(String alias){return new X509Certificate[]{cert};}
            public PrivateKey getPrivateKey(String alias){return key;}
        };
        X509TrustManager verifier=new X509TrustManager(){
            public X509Certificate[] getAcceptedIssuers(){return new X509Certificate[0];}
            public void checkClientTrusted(X509Certificate[] c,String type) throws CertificateException{
                throw new CertificateException();
            }
            public void checkServerTrusted(X509Certificate[] c,String type) throws CertificateException{
                if(c==null || c.length!=1)throw new CertificateException();
                c[0].checkValidity();
                try{
                    if(!board.equals(pin(c[0])))throw new CertificateException("设备身份已变化");
                }catch(GeneralSecurityException e){throw new CertificateException(e);}
            }
        };
        tls=SSLContext.getInstance("TLS");
        tls.init(new KeyManager[]{client},new TrustManager[]{verifier},null);
    }
    JSONObject call(String command) throws IOException {
        try(Socket socket=new Socket()){
            socket.connect(new InetSocketAddress(host,PORT),1300);
            try(SSLSocket s=(SSLSocket)tls.getSocketFactory().createSocket(socket,host.getHostAddress(),PORT,true)){
                s.setSoTimeout(5000);
                s.startHandshake();
                s.getOutputStream().write((command+"\n").getBytes(StandardCharsets.US_ASCII));
                InputStream stream=s.getInputStream();
                StringBuilder response=new StringBuilder();
                while(response.length()<1024){
                    int b=stream.read();
                    if(b<0)throw new EOFException();
                    if(b=='\n')break;
                    response.append((char)b);
                }
                if(response.length()>=1024 || !response.toString().startsWith("200 "))
                    throw new IOException("本地观看暂不可用，请检查摄像头是否有其他观看者");
                return new JSONObject(response.substring(4));
            }
        }catch(javax.net.ssl.SSLException e){

            throw new GatewayClient.LoginRequired("本地认证未通过，请使用账号登录并更新离线授权");
        }catch(org.json.JSONException e){throw new IOException(e);}
    }
}
