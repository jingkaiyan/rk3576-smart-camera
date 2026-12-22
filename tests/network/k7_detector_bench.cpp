#include "object_detection.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
using namespace rkrobot;
using Timer = std::chrono::steady_clock;

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    for (int count : {1,2}) {
        std::atomic<int> ready{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> workers;
        std::vector<std::vector<double>> ms(count);
        for (int i=0; i<count; ++i) workers.emplace_back([&,i] {
            ObjectDetector model(argv[1], i ? DetectionCores::Core1 : DetectionCores::Core0);
            model.bind_rgb_input();
            auto* rgb = model.bound_rgb_input();
            auto bytes = model.input_size()*model.input_size()*3;
            for (int p=0;p<bytes;p++) rgb[p]=(p*17+p/91)%256;
            auto run = [&]{ model.infer(rgb,bytes,16.f/9.f); };
            for (int n=0;n<8;n++) run();
            ++ready;
            while (!go) std::this_thread::yield();
            for (int n=0;n<180;n++) {
                auto start=Timer::now();
                run();
                ms[i].push_back(std::chrono::duration<double,std::milli>(Timer::now()-start).count());
            }
        });
        while (ready<count) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        auto start=Timer::now();
        go=true;
        for(auto& w:workers) w.join();
        double elapsed=std::chrono::duration<double>(Timer::now()-start).count();
        std::cout<<"workers="<<count<<" fps_including_teardown="<<180*count/elapsed;
        for(auto& v:ms) {
            std::sort(v.begin(),v.end());
            std::cout<<" p50_ms="<<v[90]<<" p95_ms="<<v[170];
        }
        std::cout<<std::endl;
    }
}
