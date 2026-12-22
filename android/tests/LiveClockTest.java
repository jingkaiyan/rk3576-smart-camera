package com.jky.camera;
public class LiveClockTest {
    public static void main(String[] args) {
        LiveClock c=new LiveClock();
        assert c.update(0,true,400)==1f;
        assert c.update(1000,true,425)==1.04f;
        assert c.update(2000,true,250)==1.02f;
        assert c.update(3000,true,120)==1f;
        assert c.update(4000,true,910)==1.08f;
        assert c.update(5000,false,500)==1f;
        assert c.update(6500,true,900)==1f;
        assert c.update(8200,true,900)==1.08f;
        assert c.update(9200,true,35)==1f;
        LiveClock lan=new LiveClock();
        assert lan.update(0,true,205,true)==1f;
        assert lan.update(200,true,205,true)==1.12f;
        assert lan.update(400,true,86,true)==1f;
        assert lan.update(430,true,205,true)==1f;
        assert lan.update(470,true,205,true)==1.05f;
        assert lan.update(500,true,54,true)==1f;
        assert lan.update(600,true,35,true)==1f;
        assert lan.update(700,true,920,true)==1f;
        assert lan.update(1200,true,920,true)==1.25f;
        assert lan.update(1500,true,340,true)==1.15f;
        assert lan.update(1700,true,180,true)==1.02f;
        assert lan.update(1900,true,50,true)==1f;
        LiveClock shock=new LiveClock();
        shock.update(0,true,180,true);
        shock.update(100,true,180,true);
        // Replay the 1321 ms high-water mark with ideal 100 ms service ticks.
        double queue=1321;
        for(int i=0;i<60;i++){
            float speed=shock.update(2900+100*i,true,Math.round(queue),true);
            assert speed>1 && speed<=1.25;
            queue-=(speed-1)*100;
        }
        assert queue<=220;
        LiveClock blocked=new LiveClock();
        assert blocked.update(0,true,1200,true)==1.25f;
        assert blocked.update(3000,true,1200,true)==1f;
        assert blocked.update(4100,true,1200,true)==1f;
        LiveClock floor=new LiveClock();
        for(int i=0;i<4;i++) floor.update(i*1000,true,510);
        assert floor.update(4000,true,510)==1f;
        assert floor.update(12000,true,510)==1f;
        LiveClock prolonged=new LiveClock();
        assert prolonged.update(0,true,1000)>1f;
        assert prolonged.update(7999,true,600)>1f;
        assert prolonged.update(8000,true,560)==1f;
    }
}
