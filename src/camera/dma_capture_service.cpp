#include "rkcam_trace.hpp"
#include "isp_selfpath.hpp"
#include <fcntl.h>
#include <sys/syscall.h>
#include <poll.h>
#include <fstream>
#ifndef SYS_pidfd_open
#if defined(__aarch64__) || defined(__x86_64__)
#define SYS_pidfd_open 434
#endif
#endif
#include "dma_frame_ipc.hpp"
#include "capture_sequence.hpp"
#include "gst_dma_camera.hpp"
#include "shared_video_source.hpp"
#include "local_socket_guard.hpp"
#include <gst/app/gstappsink.h>
#include <gst/allocators/gstdmabuf.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <array>
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstring>
#include <iostream>
#include "dma_lease_table.hpp"
#include <memory>
#include <stdexcept>
#include <vector>
#include <cerrno>

#ifdef RKROBOT_DMA_HOST_TEST
GstElement* g1_mock_pipeline(unsigned, unsigned);
#endif
namespace rkrobot::dmaipc
{
int run_service(const char* path,
                unsigned seconds,
                const volatile std::sig_atomic_t* interrupted,
                int ready_fd)
{
    unsigned pool_buffers = default_capture_buffer_count;
    if (const auto* configured = g_getenv("RKROBOT_IPC_BUFFERS"))
    {
        const std::string value(configured);
        if (value != "8" && value != "10" && value != "12")
            throw std::runtime_error("IPC buffers must be 8, 10 or 12");
        pool_buffers = std::stoul(value);
    }
    LocalSocketGuard ownership(path);
    const int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0)
    {
        throw std::runtime_error("Cannot create capture listener");
    }

    struct SampleDrop {
        void operator()(GstSample* s) const { gst_sample_unref(s); }
    };
    using Sample = std::unique_ptr<GstSample, SampleDrop>;
    struct Peer
    {
        LeaseTable<Sample> held;
        Peer(unsigned capacity, std::uint64_t generation) : held(capacity, generation) {}
        gint64 connected = g_get_monotonic_time();
        int fd{-1};
        pid_t pid{};
        int panel_pidfd{-1};
        gint64 detached{}, blank_since{};
        bool panel() const {return panel_pidfd>=0;}
        void detach(){
            if(!detached){
                held.freeze();
                detached=g_get_monotonic_time();
                ready=false;
                stopping=true;
                close(fd);
                fd=-1;
            }
        }
        bool ready{false};
        bool stopping{false};
        std::array<bool, max_capture_buffer_count> registered{};
    };

    std::vector<Peer> peers;
    std::uint64_t duplicate_ack{}, stale_ack{}, invalid_ack{}, forced_stop_leases{};
    std::uint64_t retired_panel{}, expired_hello{}, slot_peak{}, lease_timeouts{};
    const bool trace_leases = g_getenv("K7_LEASE_STATS") != nullptr;
    gint64 next_trace = 0;
    const bool split=g_getenv("K7_SPLIT_DISPLAY")!=nullptr;
    // Only the managed display can use the third slot. No PID-number-only
    // recovery and no timeout-based QBUF. Fail closed on unknown scanout.
    auto safe_to_retire=[](Peer& peer){
        if(peer.held.empty())return true;
        pollfd proc{peer.panel_pidfd,POLLIN,0};
        if(poll(&proc,1,0)!=1 || !(proc.revents&POLLIN))return false;
        std::ifstream state("/sys/kernel/debug/dri/0/summary");
        std::string line;
        bool have_port=false;
        while(std::getline(state,line)){
            if(line.find("Video Port")!=std::string::npos)have_port=true;
            if(line.find("format: NV12")!=std::string::npos){
                peer.blank_since=0;
                return false;
            }
        }
        if(!have_port||state.bad())return false;
        auto now=g_get_monotonic_time();
        if(!peer.blank_since)peer.blank_since=now;
        return now-peer.blank_since>=50000;
    };
    GstElement* pipeline = nullptr;
    GstElement* sink = nullptr;
    int camera_lease = -1;
    int camera_format_fd = -1;
    v4l2_format original{};
    bool saved = false;
    std::string failure;
    std::uint64_t frames = 0, delivered = 0, released = 0, skipped = 0, peak = 0, token = 0;
    std::uint64_t release_batch_peak = 0, admission_releases = 0;
    std::uint64_t credit_waits = 0, credit_wait_recovered = 0, credit_wait_max_us = 0;
    guint64 device_frames = 0, device_gaps = 0, capture_buffers = 0;
    std::uint64_t delivered_gaps = 0, previous_sequence = 0;
    std::uint64_t sequence_duplicates = 0, sequence_backwards = 0;
    Packet format;
    format.slot = pool_buffers;
    const bool aux = g_strcmp0(g_getenv("K7_CAPTURE_ROLE"), "selfpath") == 0;
    const bool uhd = !aux && g_strcmp0(g_getenv("RKROBOT_UPLINK_SIZE"), "2160p") == 0;
    const bool low = aux && g_strcmp0(g_getenv("K7_AUX_SIZE"), "720p") == 0;
    format.width = uhd ? 3840 : low ? 1280 : 1920;
    format.height = uhd ? 2160 : low ? 720 : 1080;
    format.stride = format.width;
    format.bytes = format.width * format.height * 3 / 2;
    try
    {
        if (getrandom(&format.generation, sizeof(format.generation), 0) != sizeof(format.generation)
            || !format.generation)
        {
            throw std::runtime_error("Cannot create capture generation");
        }
        bind_private(listener, path);
        ownership.mark_bound();
        if (listen(listener, 2))
        {
            throw std::runtime_error("Cannot listen on DMA capture socket");
        }
#ifdef RKROBOT_DMA_HOST_TEST
        pipeline = g1_mock_pipeline(pool_buffers, format.bytes);
#else
        const char* node = aux ? "/dev/video52" : "/dev/video51";
        camera_lease = acquire_k7_camera_lease(node);
        if (aux)
            prepare_selfpath(node, g_strcmp0(g_getenv("RKROBOT_UPLINK_SIZE"), "1080p") == 0 ? 1920 : 3840);
        camera_format_fd = open(node, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        original.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (camera_format_fd < 0 || ioctl(camera_format_fd, VIDIOC_G_FMT, &original))
        {
            throw std::runtime_error("Cannot snapshot camera format");
        }
        saved = true;
        if (!register_dma_camera())
        {
            throw std::runtime_error("Cannot register camera source");
        }
        // The capture owner must preserve sequence continuity before consumer admission.
        // Keep the handoff bounded to one sample without silently discarding it.
        const auto graph = std::string("rkdmacamerasrc name=camera device=") + node + " width=" + std::to_string(format.width)
                           + " height=" + std::to_string(format.height) + " framerate=60 capture-buffers="
                           + std::to_string(pool_buffers)
                           + " ! appsink name=frames sync=false max-buffers=1 drop=false enable-last-sample=false";
        pipeline = gst_parse_launch(graph.c_str(), nullptr);
#endif
        if (!pipeline)
        {
            throw std::runtime_error("Cannot create capture pipeline");
        }
        sink = gst_bin_get_by_name(GST_BIN(pipeline), "frames");
        if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        {
            throw std::runtime_error("Capture start failed");
        }
        std::array<std::pair<dev_t, ino_t>, max_capture_buffer_count> identities{};
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        std::cout << "DMA capture service bound generation=" << format.generation << std::endl;
        auto drain_releases = [&]()
        {
            const auto before = released;
            unsigned batch = 0;
            for (auto it = peers.begin(); it != peers.end();)
            {
                if(it->detached){
                    if(!safe_to_retire(*it)){
                        if(g_get_monotonic_time()-it->detached>1500000)
                            throw std::runtime_error("Cannot prove panel DMA retirement");
                        ++it;
                        continue;
                    }
                    std::cout<<"event=panel_retired pid="<<it->pid<<" leases="<<it->held.size()<<std::endl;
                    retired_panel += it->held.size();
                    released += it->held.size();
                    // Erasing the peer drops its sample references after retirement.
                    close(it->panel_pidfd);
                    it=peers.erase(it);
                    continue;
                }
                // A noisy socket must not monopolize the capture thread.
                if (batch >= 32) { ++it; batch = 0; continue; }
                if (!it->ready && !it->stopping && g_get_monotonic_time()-it->connected > 3000000) {
                    close(it->fd);
                    if (it->panel()) close(it->panel_pidfd);
                    ++expired_hello;
                    it = peers.erase(it);
                    batch = 0;
                    continue;
                }
                Packet packet;
                int fd = -1;
                Receive status;
                try{status=receive(it->fd,packet,fd,true);}
                catch(const std::runtime_error&){
                    if(!it->panel())throw;
                    status=Receive::Closed;
                }
                if (fd >= 0)
                {
                    close(fd);
                    throw std::runtime_error("Unexpected client descriptor");
                }
                if (status == Receive::Closed)
                {
                    if(it->panel()){
                        it->detach();
                        continue;
                    }
                    if (!it->held.empty())
                    {
                        throw std::runtime_error(
                            "Consumer disconnected with live DMA leases; capture stopped");
                    }
                    close(it->fd);
                    it = peers.erase(it);
                    continue;
                }
                if (status == Receive::Message)
                {
                    ++batch;
                    if (!it->ready && !it->stopping && packet.kind == Kind::Hello
                        && packet.width == format.width && packet.height == format.height
                        && packet.fps == format.fps)
                    {
                        send(it->fd, format);
                        it->ready = true;
                    }
                    else if (packet.kind == Kind::Release)
                    {
                        // Last-ref reset may synchronously QBUF. Timestamp receipt, publish only accepted ACKs.
                        const auto received_ns = rkcam::endpoint() ? rkcam::now() : 0;
                        switch (it->held.acknowledge(packet))
                        {
                        case AckResult::Accepted: rkcam::emit(rkcam::Release, packet, it->pid, 0, received_ns); ++released; break;
                        case AckResult::Duplicate: ++duplicate_ack; break;
                        case AckResult::Stale: ++stale_ack; break;
                        case AckResult::Invalid: ++invalid_ack; break;
                        }
                    }
                    else if (it->ready && packet.kind == Kind::Stop
                             && packet.generation == format.generation)
                    {
                        it->ready = false;
                        it->stopping = true;
                        auto ack = format;
                        ack.kind = Kind::Stop;
                        ack.slot = 0;
                        send(it->fd, ack);
                    }
                    else
                    {
                        // No lease can exist before Hello. Reject an incompatible
                        // viewer without taking down capture and every other peer.
                        if (!it->ready && !it->stopping && packet.kind == Kind::Hello
                            && it->held.empty())
                        {
                            std::cerr << "event=dma_hello_rejected pid=" << it->pid
                                      << " requested=" << packet.width << "x" << packet.height
                                      << "@" << packet.fps << " active=" << format.width
                                      << "x" << format.height << "@" << format.fps << std::endl;
                            close(it->fd);
                            if (it->panel()) close(it->panel_pidfd);
                            it = peers.erase(it);
                            batch = 0;
                            continue;
                        }
                        throw std::runtime_error("Invalid consumer request");
                    }
                    continue;
                }
                ++it;
                batch = 0;
            }
            release_batch_peak = std::max(release_batch_peak, released - before);
            return released - before;
        };
        while ((!seconds || std::chrono::steady_clock::now() < deadline)
               && (!interrupted || !*interrupted))
        {
            int accepted = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
            if (accepted >= 0)
            {
                if (peers.size() >= (split?3u:2u))
                {
                    close(accepted);
                }
                else
                {
                    try
                    {
                        require_peer(accepted);
                    }
                    catch (...)
                    {
                        close(accepted);
                        throw;
                    }
                    Peer peer(pool_buffers, format.generation);
                    peer.fd = accepted;
                    ucred credentials{};
                    socklen_t credential_bytes = sizeof(credentials);
                    if (getsockopt(accepted, SOL_SOCKET, SO_PEERCRED, &credentials, &credential_bytes))
                        { close(accepted); throw std::runtime_error("Cannot identify capture consumer"); }
                    peer.pid = credentials.pid;
                    if(split){
                        std::string name;
                        std::getline(std::ifstream("/proc/"+std::to_string(peer.pid)+"/comm"),name);
                        const bool panel=name=="video_ui";
                        const auto panels=std::count_if(peers.begin(),peers.end(),[](const Peer& p){return p.panel();});
                        if((panel && panels) || (!panel && peers.size()-panels>=2)){
                            close(accepted);
                            continue;
                        }
                        if(panel){
                            peer.panel_pidfd=static_cast<int>(syscall(SYS_pidfd_open,peer.pid,0));
                            if(peer.panel_pidfd<0){close(accepted);continue;}
                        }
                        std::cout<<"event=dma_join pid="<<peer.pid<<" optional="<<panel<<std::endl;
                    }
                    peers.push_back(std::move(peer));
                }
            }
            drain_releases();
            const auto now_us = g_get_monotonic_time();
            for (const auto& peer : peers)
                if (!peer.detached && peer.held.overdue(now_us, 1000000))
                {
                    ++lease_timeouts;
                    throw std::runtime_error("DMA consumer lease deadline exceeded");
                }
            auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_MSECOND);
            if (!sample)
            {
                auto* bus = gst_element_get_bus(pipeline);
                auto* error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                gst_object_unref(bus);
                if (error)
                {
                    gst_message_unref(error);
                    throw std::runtime_error("Camera pipeline failed");
                }
                continue;
            }
            std::unique_ptr<GstSample, decltype(&gst_sample_unref)> guard(sample, gst_sample_unref);
            auto* buffer = gst_sample_get_buffer(sample);
            auto* memory = gst_buffer_peek_memory(buffer, 0);
            if (gst_buffer_n_memory(buffer) != 1 || !gst_is_dmabuf_memory(memory))
            {
                throw std::runtime_error("Capture did not produce single-FD DMA-BUF");
            }
            const int dma_fd = gst_dmabuf_memory_get_fd(memory);

            struct stat stat
            {
            };

            if (fstat(dma_fd, &stat))
            {
                throw std::runtime_error("Cannot identify capture buffer");
            }
            unsigned slot = 0;
            while (slot < max_capture_buffer_count && identities[slot].second
                   && identities[slot] != std::make_pair(stat.st_dev, stat.st_ino))
            {
                ++slot;
            }
            if (slot >= pool_buffers)
            {
                throw std::runtime_error("Capture pool exceeded negotiated size");
            }
            identities[slot] = std::make_pair(stat.st_dev, stat.st_ino);
            Packet frame = format;
            frame.kind = Kind::Frame;
            frame.slot = slot;
            frame.sequence = GST_BUFFER_OFFSET(buffer);
            frame.token = ++token;
            frame.timestamp_ns = gst_element_get_base_time(pipeline) + GST_BUFFER_PTS(buffer);
            uint64_t missing=0;
            if (frames)
            {
                const auto step = compare_capture_sequence(previous_sequence, frame.sequence);
                missing=step.missing;
                delivered_gaps += step.missing;
                sequence_duplicates += step.kind == SequenceKind::Duplicate;
                sequence_backwards += step.kind == SequenceKind::Backward;
            }
            rkcam::emit(rkcam::Capture,frame,getpid(),missing);
            rkcam::emit(rkcam::DmaObject,frame,getpid(),stat.st_ino);
            previous_sequence = frame.sequence;
            ++frames;
            if (frames == 1)
            {
                // Report readiness only after a real ISP frame, not just bind()/PLAYING.
                if (ready_fd >= 0)
                {
                    ssize_t sent;
                    do
                    {
                        sent = write(ready_fd, &format.generation, sizeof(format.generation));
                    } while (sent < 0 && errno == EINTR);
                    close(ready_fd);
                    ready_fd = -1;
                    if (sent != sizeof(format.generation))
                    {
                        throw std::runtime_error("Capture supervisor readiness channel closed");
                    }
                }
                std::cout << "DMA capture service ready generation=" << format.generation
                          << std::endl;
            }
            // ACKs may arrive while waiting for the next ISP sample. Reclaim them
            // before admission rather than dropping a frame against stale credit.
            admission_releases += drain_releases();
            std::bitset<max_capture_buffer_count> shared_slots;
            auto refresh_shared_slots = [&]()
            {
                shared_slots.reset();
                for (const auto& peer : peers)
                    peer.held.visit([&](const Packet& f, gint64) { shared_slots.set(f.slot); });
            };
            refresh_shared_slots();
            if (shared_slots.test(slot))
                throw std::runtime_error("Camera returned a slot with outstanding DMA leases");
            auto lacks_credit = [&]()
            {
                return std::any_of(peers.begin(), peers.end(), [&](const Peer& peer)
                {
                    return peer.ready && !peer.panel() && !frame_credit_available(
                        peer.held.size(), shared_slots.count(), shared_slots.test(slot), pool_buffers);
                });
            };
            if (lacks_credit())
            {
                ++credit_waits;
                std::array<int, 2> sockets{-1, -1};
                const auto update_sockets = [&]()
                {
                    sockets.fill(-1);
                    std::size_t index=0;
                    for(const auto& p:peers)
                        if(!p.panel() && index<sockets.size())sockets[index++]=p.fd;
                };
                update_sockets();
                const auto result = wait_for_frame_credit(sockets,
                    [&] { return !lacks_credit(); },
                    [&]
                    {
                        admission_releases += drain_releases();
                        refresh_shared_slots();
                        update_sockets();
                    });
                credit_wait_recovered += result.recovered;
                credit_wait_max_us = std::max(credit_wait_max_us, result.elapsed_us);
            }
            for (auto& peer : peers)
            {
                if (!peer.ready)
                {
                    continue;
                }
                if (!frame_credit_available(peer.held.size(), shared_slots.count(),
                                            shared_slots.test(slot), pool_buffers))
                {
                    rkcam::emit(rkcam::Skip,frame,peer.pid);
                    ++skipped;
                    if (skipped <= 16)
                    {
                        const auto now = std::uint64_t(g_get_monotonic_time()) * 1000;
                        std::uint64_t oldest_age_ns = 0;
                        peer.held.visit([&](const Packet& f, gint64) {
                            if (now >= f.timestamp_ns)
                                oldest_age_ns = std::max(oldest_age_ns, now - f.timestamp_ns);
                        });
                        std::cerr << "event=credit_skip pid=" << peer.pid
                                  << " sequence=" << frame.sequence
                                  << " consumer_held=" << peer.held.size()
                                  << " shared_slots=" << shared_slots.count()
                                  << " oldest_age_us=" << oldest_age_ns / 1000 << std::endl;
                    }
                    continue;
                }
                peer.held.hold(frame, Sample(gst_sample_ref(sample)), g_get_monotonic_time());
                shared_slots.set(slot);
                try{
                if (!peer.registered[slot])
                {
                    auto registration = frame;
                    registration.kind = Kind::Register;
                    send(peer.fd, registration, dma_fd);
                    peer.registered[slot] = true;
                }
                send(peer.fd, frame);
                ++delivered;
                }catch(const std::runtime_error&){
                    if(!peer.panel())throw;
                    peer.detach();
                }
            }
            std::uint64_t held = 0;
            for (const auto& peer : peers)
            {
                held += peer.held.size();
            }
            peak = std::max(peak, held);
            slot_peak = std::max<std::uint64_t>(slot_peak, shared_slots.count());
            if (trace_leases && now_us >= next_trace)
            {
                next_trace = now_us + 1000000;
                for (const auto& peer : peers)
                {
                    gint64 oldest_us = 0;
                    peer.held.visit([&](const Packet&, gint64 since) {
                        oldest_us = std::max(oldest_us, now_us - since);
                    });
                    std::cout << "event=dma_lease gen=" << format.generation
                              << " role=" << (aux ? "aux" : "main") << " pid=" << peer.pid
                              << " held=" << peer.held.size() << " oldest_us=" << oldest_us
                              << " shared_slots=" << shared_slots.count()
                              << " duplicate=" << duplicate_ack << " stale=" << stale_ack
                              << " invalid=" << invalid_ack << std::endl;
                }
            }
        }
    }
    catch (const std::exception& error)
    {
        failure = error.what();
    }
    // Stop writes before dropping uncertain consumer leases. Never QBUF on timeout.
    if (pipeline)
    {
        auto* camera = gst_bin_get_by_name(GST_BIN(pipeline), "camera");
        if (camera)
        {
            g_object_get(camera, "capture-frames", &device_frames,
                         "sequence-gaps", &device_gaps, "pool-size", &capture_buffers, nullptr);
            gst_object_unref(camera);
        }
        gst_element_set_state(pipeline, GST_STATE_NULL);
    }
    for (auto& peer : peers)
    {
        forced_stop_leases += peer.held.size();
        if(peer.fd>=0)close(peer.fd);
        if(peer.panel())close(peer.panel_pidfd);
    }
    peers.clear(); // Drop remaining samples only after camera shutdown.
    if (sink)
    {
        gst_object_unref(sink);
    }
    if (pipeline)
    {
        gst_object_unref(pipeline);
    }
    if (saved && ioctl(camera_format_fd, VIDIOC_S_FMT, &original))
    {
        failure = "Camera format restore failed";
    }
    if (camera_format_fd >= 0)
        close(camera_format_fd);
    if (camera_lease >= 0)
    {
        close(camera_lease);
    }
    close(listener);
    if (ready_fd >= 0)
    {
        close(ready_fd);
    }
    std::cout << "{\"frames\":" << frames << ",\"delivered\":" << delivered
              << ",\"released\":" << released << ",\"credit_skips\":" << skipped
              << ",\"release_batch_peak\":" << release_batch_peak
              << ",\"admission_releases\":" << admission_releases
              << ",\"credit_waits\":" << credit_waits
              << ",\"credit_wait_recovered\":" << credit_wait_recovered
              << ",\"credit_wait_max_us\":" << credit_wait_max_us
              << ",\"capture_buffers\":" << capture_buffers
              << ",\"device_frames\":" << device_frames
              << ",\"device_sequence_gaps\":" << device_gaps
              << ",\"delivery_sequence_gaps\":" << delivered_gaps
              << ",\"sequence_duplicates\":" << sequence_duplicates
              << ",\"sequence_backwards\":" << sequence_backwards
              << ",\"duplicate_ack\":" << duplicate_ack
              << ",\"stale_ack\":" << stale_ack
              << ",\"invalid_ack\":" << invalid_ack
              << ",\"expired_hello\":" << expired_hello
              << ",\"lease_timeouts\":" << lease_timeouts
              << ",\"retired_panel\":" << retired_panel
              << ",\"stop_leases\":" << forced_stop_leases
              << ",\"peak_shared_slots\":" << slot_peak
              << ",\"peak_consumer_leases\":" << peak
              << ",\"failed\":" << (failure.empty() ? "false" : "true") << "}" << std::endl;
    if (!failure.empty())
    {
        std::cerr << failure << std::endl;
    }
    return failure.empty() ? 0 : 1;
}
} // namespace rkrobot::dmaipc
