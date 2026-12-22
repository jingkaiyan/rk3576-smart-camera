#include <sys/stat.h>
#include <cerrno>
#include "ai_frame_budget.hpp"
#include "vision_load.hpp"
#include "aux_phase.hpp"
#include <fstream>
// Two separate processes: raw video -> latest metadata; encoded AUs + metadata -> clips.
#include "detection_worker.hpp"
#include "shared_video_source.hpp"
#include "event_recording.hpp"
#include "roi_monitor.hpp"
#include "encoded_pool.hpp"
#include <QCoreApplication>
#include <QFile>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <gst/gst.h>
#include <algorithm>
#include <csignal>
#include <iostream>
#include <unistd.h>
using namespace rkrobot;
namespace {
volatile std::sig_atomic_t done=0;
const char* people="/run/rk3576-monitor/people.json";
const char* status="/run/rk3576-monitor/events.json";
const char* manual="/run/rk3576-monitor/manual";
const char* demand="/run/rk3576-monitor/preroll";
const char* armed="/data/device/event-armed.json";
QJsonObject readObject(const char* path){
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly))return {};
    return QJsonDocument::fromJson(f.read(65536)).object();
}
void save(const char* path,const QByteArray& bytes){
    QSaveFile out(path);
    if(!out.open(QIODevice::WriteOnly)||out.write(bytes)!=bytes.size()||!out.commit())
        throw std::runtime_error("Cannot commit monitor state");
}
void publish(const char* path,const QJsonObject& json){
    save(path,QJsonDocument(json).toJson(QJsonDocument::Compact));
}
QJsonArray rectangles(const std::vector<Detection>& boxes,bool scores){
    QJsonArray out;
    for(auto& b:boxes){
        QJsonArray r{b.x,b.y,b.width,b.height};
        if(scores)r.append(b.score);
        out.append(r);
        if(out.size()==32)break;
    }
    return out;
}

bool video_healthy(EncoderWindow& window, std::uint64_t now)
{
    std::uint64_t t,r,s,e;
    if (!(std::ifstream("/run/rk3576-monitor/encoder.progress") >> t >> r >> s >> e))
        return false;
    return window.observe(now,t,r,s,e);
}
void vision(const char* model)
{
    const bool fhd = g_strcmp0(g_getenv("RKROBOT_UPLINK_SIZE"), "1080p") == 0;
    auto source = std::make_shared<SharedVideoSource>(true, fhd ? "1080p60" : "4k60");
    DetectionWorker detector;
    const bool boost = g_strcmp0(g_getenv("K7_AI_ADAPTIVE"),"1")==0
                       && (!g_getenv("K7_AUX_SOCKET") || (fhd && g_strcmp0(g_getenv("K7_AUX_FULL_AI"),"1")==0));
    const unsigned ceiling = g_getenv("K7_AUX_SOCKET") ? 60 / aux_period() : 30;
    AiFrameBudget budget(boost ? 60u : ceiling);
    EncoderWindow video;
    SceneBudget scene;
    VisionSampler sensors;
    VisionAdmission admission;
    // This mirrors ConditionFileNotEmpty in rk3576-camera-substreams.
    // If another owner may need video52, keep capture on the main subscription.
    auto reserved = []
    {
        if (g_getenv("K7_AUX_SOCKET")) return false;
        struct stat st
        {
        };
        if (::stat("/data/device/substream.key", &st) == 0)
        {
            return st.st_size > 0;
        }
        return errno != ENOENT;
    };
    bool direct = !reserved() && g_strcmp0(g_getenv("K7_DMA_COLOR"), "0") != 0
                  && !g_getenv("RKROBOT_AI_SELFPATH");
    if (direct)
    {
        try
        {
            detector.start(source, model, DetectionCores::Split, true, budget.rate(), true);
        }
        catch (const std::exception& e)
        {
            std::cerr << "event=ai_dma_init_fallback error=" << e.what() << '\n';
            detector.stop();
            direct = false;
        }
    }
    if (!direct)
    {
        detector.start(source, model, DetectionCores::Split, false, budget.rate());
    }
    std::uint64_t offset = 0;
    auto window = gst_util_get_timestamp();
    std::uint64_t frames = 0, expired = 0, gaps = 0, previous = 0;
    AiObservations observations;
    const bool trace=g_getenv("K7_AI_STATS")!=nullptr;
    while (!done)
    {
        source->check();
        auto snap = detector.snapshot();
        if (!snap.error.empty()
            || (direct && gst_util_get_timestamp() - window >= GST_SECOND && reserved()))
        {
            if (!direct)
            {
                throw std::runtime_error(snap.error);
            }
            std::cerr << "event=ai_dma_fallback error=" << snap.error << '\n';
            detector.stop();
            direct = false;
            budget = AiFrameBudget();
            offset = snap.frames;
            frames = previous = offset;
            expired = 0;
            observations = {};
            gaps = source->snapshot().capture_sequence_gaps;
            window = gst_util_get_timestamp();
            detector.start(source,model,DetectionCores::Split,false,budget.rate());
            continue;
        }
        snap.frames+=offset;
        const auto now=gst_util_get_timestamp();
        const double age=snap.input_ns && now>=snap.input_ns ?
            double(now-snap.input_ns)/GST_MSECOND : 1000.;
        if(age>250) snap.usable=false;
        if(snap.frames!=previous)
            observations.record(age,snap.preprocess_ms,snap.inference_ms);
        if(boost && direct && snap.usable && snap.frames!=previous) {
            const auto b=snap.boxes.empty()?Detection{}:snap.boxes.front();
            scene.observe(snap.input_ns,snap.boxes.size(),b.x+b.width/2,b.y+b.height/2,
                snap.motion.ready && !snap.motion.scene_change && !snap.motion.regions.empty(),
                snap.motion.changed_fraction);
        }
        previous=snap.frames;
        if(now-window>=GST_SECOND){
            const auto input=source->snapshot();
            const auto missed=input.capture_sequence_gaps>=gaps ? input.capture_sequence_gaps-gaps : 0;
            const bool healthy=!boost || !direct || video_healthy(video,now);
            const double seconds=double(now-window)/GST_SECOND;
            const auto age95=observations.percentile(95);
            const auto stale=snap.expired_inputs>=expired ? snap.expired_inputs-expired : 0;
            const auto results=snap.frames>=frames ? snap.frames-frames : 0;
            const bool adaptive=boost && direct;
            const auto load=adaptive?sensors.sample(seconds):VisionLoad{};
            const auto cap=admission.update(load);
            const auto target=adaptive?scene.finish():budget.ceiling();
            auto rate=budget.update(missed,stale,observations.late,results,snap.usable,
                                    healthy,seconds,age95,observations.cost(),
                                    std::min(target,cap),adaptive && cap==60);
            if(trace || rate!=detector.rate_limit()){
                std::cerr<<"event=ai_budget rate="<<rate<<" from="<<detector.rate_limit()
                         <<" target="<<target<<" cap="<<cap<<" pressure="<<admission.reason
                         <<" ddr="<<load.ddr<<" storage="<<load.busy_io<<" buffers="<<load.buffers
                         <<" npu="<<load.npu
                         <<" reason="<<budget.reason()<<" cooldown="<<budget.cooldown()
                         <<" video_ok="<<healthy<<" gaps="<<missed<<" expired="<<stale
                         <<" late="<<observations.late<<" fps="<<results/seconds
                         <<" samples="<<observations.count<<" age50_ms="<<observations.percentile(50)
                         <<" age95_ms="<<age95<<" age99_ms="<<observations.percentile(99)
                         <<" cost_ms="<<observations.cost()<<" at_ns="<<now<<'\n';
            }
            if(rate!=detector.rate_limit())
                detector.set_rate_limit(rate);
            window=now;
            gaps=input.capture_sequence_gaps;
            frames=snap.frames;
            expired=snap.expired_inputs;
            observations={};
        }
        const auto overlays=snap.usable ? detector.display_boxes(snap.input_ns):std::vector<Detection>{};
        QJsonArray forecast;
        if(!overlays.empty()) {
            for(unsigned i=1;i<=3;i++)
                forecast.append(rectangles(detector.display_boxes(snap.input_ns+i*GST_SECOND/60),false));
            if(detector.snapshot().frames!=snap.frames) forecast=QJsonArray{};
        }
        publish(people,{{"forecast60",forecast},{"active",snap.active},{"ready",snap.usable},{"rate",int(detector.rate_limit())},
                        {"ceiling",int(budget.ceiling())},{"frame",double(snap.frames)},{"input",QString::number(qulonglong(snap.input_ns))},
                        {"time",QString::number(qulonglong(now))},{"inference",snap.inference_ms},
                        {"directDma",direct},{"preprocess",snap.preprocess_ms},{"age",age},{"expired",double(snap.expired_inputs)},{"ipcGaps",double(gaps)},{"size",snap.input_size},
                        {"people",rectangles(overlays,false)},{"hits",int(snap.boxes.size())},
                        {"raw",rectangles(snap.boxes,true)},{"regions",rectangles(snap.motion.regions,true)},
                        {"motion",snap.motion.ready&&!snap.motion.scene_change},
                        {"fraction",snap.motion.changed_fraction}});
        detector.wait_for_result(previous);
    }
    detector.stop();
    unlink(people);
}
void observe(EventRecorder& recorder,quint64& previous,RoiMonitor& roi){
    auto sample=readObject(people);
    auto pts=sample["input"].toString().toULongLong();
    auto now=gst_util_get_timestamp();
    if(!sample["ready"].toBool()||pts<=previous||pts>now||now-pts>250*GST_MSECOND)return;
    previous=pts;
    auto hits=sample["raw"].toArray();
    Detection best{};
    std::vector<Detection> boxes;
    for(auto v:hits){
        auto r=v.toArray();
        if(r.size()==5)
            boxes.push_back({float(r[0].toDouble()),float(r[1].toDouble()),float(r[2].toDouble()),
                  float(r[3].toDouble()),float(r[4].toDouble()),0});
    }
    const bool motion=sample["motion"].toBool()&&!sample["regions"].toArray().isEmpty();
    for(const auto& b:boxes)if(b.score>best.score)best=b;
    roi.observe(sample["frame"].toDouble(),(now-pts)/1e6,boxes,now/GST_MSECOND);
    const auto region=roi.snapshot();
    recorder.observe(region.enabled?region.occupied:!boxes.empty(),motion,pts,
                     !region.enabled&&best.score>=.80f?&best:nullptr);
}
void events(const char* directory,bool once){
    RoiMonitor roi;
    bool triggered=false;
    auto started=g_get_monotonic_time();
    std::unique_ptr<EventRecorder> recorder;
    std::unique_ptr<EncodedReader> input;
    quint64 previous=0,frames=0;
    gint64 update=0,last=0;
    unlink(manual);
    while(!done){
        auto now=g_get_monotonic_time();
        if(now>=update){
            auto request=once?QJsonObject{{"pre",2},{"post",3},{"motion",false},{"person",true}}:readObject(armed);
            if(once && (now-started)>90000000)throw std::runtime_error("Test timed out");
            if(request.isEmpty() && recorder){
                input.reset();
                recorder->close();
                recorder.reset();
                unlink(demand);
            }
            if(!request.isEmpty()&&!recorder){
                EventRecordingPolicy policy;
                policy.pre_seconds=std::clamp(request["pre"].toInt(5),1,10);
                policy.post_seconds=std::clamp(request["post"].toInt(15),1,30);
                policy.record_person=request["person"].toBool(true);
                policy.record_motion=request["motion"].toBool(true);
                policy.ring_bytes=40ull*1024*1024;
                policy.queue_bytes=64ull*1024*1024;
                roi=RoiMonitor{};
                auto region=request["region"].toArray();
                if(region.size()==4){
                    if(!roi.configure({region[0].toDouble(),region[1].toDouble(),region[2].toDouble(),region[3].toDouble()}))
                        throw std::runtime_error("Invalid region");
                    roi.set_enabled(true);
                }
                recorder=std::make_unique<EventRecorder>(directory,policy);
                input=std::make_unique<EncodedReader>("k7-events-v1",true);
                last=now;
                frames=previous=0;
            }
            QJsonObject state;
            if(recorder){
                save(demand,QByteArray::number(qlonglong(now+3000000)));
                if(now-last>6000000)throw std::runtime_error("Encoded stream timeout");
                if(!unlink(manual)){
                    const auto ts=gst_util_get_timestamp();
                    recorder->trigger("manual-"+std::to_string(ts),"manual",ts);
                }
                state=recorder->snapshot();
                if(once && state["accepted"].toInt()>0)triggered=true;
                if(once && state["completed"].toInt()>0){
                    std::cout<<"event=clip_verified_by_store frames="<<frames<<" observed="<<previous<<std::endl;
                    break;
                }
                state["frames"]=double(frames);
                state["observation"]=QString::number(previous);
            }
            state["enabled"]=bool(recorder);
            state["stamp"]=QString::number(qlonglong(now));
            publish(status,state);
            update=now+200000;
        }
        if(!recorder){usleep(100000);continue;}
        if(auto* au=input->next(50)){
            // The pool carries absolute capture PTS for this subscription.
            recorder->push(au,1);
            gst_buffer_unref(au);
            ++frames;
            last=g_get_monotonic_time();
            if(!once || (!triggered && frames>=130))observe(*recorder,previous,roi);
        }
    }
    if(recorder)recorder->close();
    unlink(demand);
    unlink(status);
}
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    gst_init(&argc,&argv);
    std::signal(SIGINT,[](int){done=1;});
    std::signal(SIGTERM,[](int){done=1;});
    try{
        if(argc!=3)return 2;
        if(std::string(argv[1])=="vision")vision(argv[2]);
        else if(std::string(argv[1])=="events")events(argv[2],false);
        else if(std::string(argv[1])=="verify-event" && std::string(argv[2])=="/run/k7-event-check")events(argv[2],true);
        else return 2;
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
}
