package com.jky.camera;
class G4LanPrefixTest{
    static byte[] a(int... x){byte[] b=new byte[x.length];for(int i=0;i<b.length;i++)b[i]=(byte)x[i];return b;}
    public static void main(String[] args){
        byte[] local=a(192,168,0,190);
        assert G4LanPrefix.same(local,24,a(192,168,0,166));
        assert !G4LanPrefix.same(local,24,a(192,168,1,166));
        assert G4LanPrefix.same(local,25,a(192,168,0,166));
        assert !G4LanPrefix.same(local,25,a(192,168,0,33));
        assert !G4LanPrefix.same(local,0,a(192,168,0,166));
        assert !G4LanPrefix.same(local,24,a(127,0,0,1));
        assert !G4LanPrefix.same(a(224,1,0,1),16,a(224,1,0,4));
        assert !G4LanPrefix.same(local,24,new byte[16]);
    }
}
