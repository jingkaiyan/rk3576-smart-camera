package com.jky.camera;

interface LivePlayer {
    void start();
    void close();
    boolean updatePolicy(int requestedHeight, boolean automatic);
    void setSound(boolean enabled);
}
