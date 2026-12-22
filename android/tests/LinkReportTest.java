package com.jky.camera;
final class LinkReportTest {
    public static void main(String[] args){
        assert LinkReport.sample(8000,50000,15,0,0,60,60,0,80).equals("0a8000a50000");
        assert LinkReport.sample(8000,50000,15,0,0,30,60,0,80).startsWith("2a");
        assert LinkReport.sample(4200,3800,200,12,3,45,60,0,80).startsWith("1a");
        assert LinkReport.sample(0,0,0,0,0,0,60,0,0).isEmpty();
    }
}
