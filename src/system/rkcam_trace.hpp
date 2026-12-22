#pragma once
#include "dma_frame_ipc.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace rkcam {
enum Stage : unsigned { Capture=1, Receive, Release, Input, Output, Unmatched, Skip, RgaStart, RgaDone, InferStart, InferDone, Display, DisplayDone, AckSend, DmaObject };
struct Event {
    uint64_t ns, generation, token, value, lost;
    uint32_t sequence, slot, peer, stage;
};
static_assert(sizeof(Event)==56);
inline uint64_t now() noexcept {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC,&t);
    return uint64_t(t.tv_sec)*1000000000+t.tv_nsec;
}
inline const char* endpoint() noexcept {
    static const char* path=[]() -> const char* {
        auto p=std::getenv("K7_FRAME_TRACE");
        return p && *p=='/' && strlen(p)<sizeof(sockaddr_un::sun_path) ? p : nullptr;
    }();
    return path;
}
// One nonblocking sender per thread. A missing recorder must never hold a lease.
inline void emit(Stage stage,const rkrobot::dmaipc::Packet& p,unsigned peer,uint64_t value=0,uint64_t stamp=0) noexcept {
    auto path=endpoint();
    if (!path) return;
    int saved=errno;
    struct Sender {
        int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
        uint64_t lost=0;
        ~Sender(){ if(fd>=0) close(fd); }
    };
    thread_local Sender sender;
    sockaddr_un addr{};
    addr.sun_family=AF_UNIX;
    memcpy(addr.sun_path,path,strlen(path)+1);
    Event e{stamp ? stamp : now(),p.generation,p.token,value,sender.lost,p.sequence,p.slot,peer,stage};
    if (sendto(sender.fd,&e,sizeof(e),MSG_DONTWAIT|MSG_NOSIGNAL,
               reinterpret_cast<sockaddr*>(&addr),sizeof(addr))!=sizeof(e)) {
        // The recorder intentionally exists only during a sample window.
        if(errno==ENOENT || errno==ECONNREFUSED) sender.lost=0;
        else ++sender.lost;
    }
    else sender.lost=0;
    errno=saved;
}
}
