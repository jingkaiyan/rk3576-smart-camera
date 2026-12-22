package com.jky.camera;
public class PlaybackHealthTest {
    public static void main(String[] args){
        PlaybackHealth p=new PlaybackHealth();
        p.reset(0);
        for(int i=1;i<=3;i++)assert p.sample(1000*i,60,32,140,10)==(i==3?-1:0);
        p.reset(0);
        for(int i=1;i<=10;i++)assert p.sample(1000*i,30,29,150,10)==(i==10?1:0);
        assert p.sample(15000,30,0,0,10)==0;
        for(int i=16;i<=18;i++)assert p.sample(1000*i,30,30,1500,10)==(i==18?-1:0);
        p.reset(0);
        for(int i=1;i<=40;i++)assert p.sample(1000*i,30,i%3==0?30:16,155,10)==0;
    }
}
