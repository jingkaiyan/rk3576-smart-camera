package com.jky.camera;

/** A DNS-SD result is not authority to contact an address off this Wi-Fi link. */
final class G4LanPrefix {
    static boolean same(byte[] local, int bits, byte[] remote) {
        if(local==null || remote==null || local.length!=4 || remote.length!=4 ||
           bits<1 || bits>32 || (remote[0]&255)>=224 || (remote[0]&255)==127 || remote[0]==0) return false;
        for(int i=0;i<4;i++) {
            int n=Math.min(8,Math.max(0,bits-8*i));
            int mask=(255 << (8-n)) & 255;
            if(((local[i]^remote[i]) & mask)!=0) return false;
        }
        return true;
    }
}
