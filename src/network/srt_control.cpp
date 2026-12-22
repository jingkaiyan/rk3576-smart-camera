#include <glib.h>
#include "srt_control.hpp"
#include "k7_lan.hpp"
#include <gst/gst.h>


#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>

namespace rkrobot
{
namespace
{
// Leases are renewed by the active owner. A crashed process cannot pin the encoder.
bool renew(const char* name, unsigned seconds)
{
    const std::string path = std::string("/run/rk3576-srt/") + name;
    const auto temp = path + ".new";
    std::ofstream out(temp);
    out << g_get_monotonic_time() + seconds * G_USEC_PER_SEC;
    out.close();
    if (!out || std::rename(temp.c_str(), path.c_str()))
        return false;
    return true;
}

void write_all(int fd, const std::string& text)
{
    size_t offset = 0;
    while (offset < text.size())
    {
        auto size = send(fd, text.data() + offset, text.size() - offset, MSG_NOSIGNAL);
        if (size <= 0)
        {
            return;
        }
        offset += static_cast<size_t>(size);
    }
}

void respond(int fd, int code, const std::string& body = "", const std::string& location = "")
{
    std::string header = "HTTP/1.1 " + std::to_string(code)
                         + " Result\r\nConnection: close\r\n"
                         + (code == 200 ? "Content-Type: application/json" : "Content-Type: application/json")
                         + "\r\nContent-Length: "
                         + std::to_string(body.size()) + "\r\n";
    if (!location.empty())
    {
        header += "Location: " + location + "\r\n";
    }
    write_all(fd, header + "\r\n" + body);
}
} // namespace

struct SrtControl::Impl
{
    std::string token;
    std::atomic<bool> stop{false};
    std::atomic<unsigned> count{0};
    int listener = -1;
    std::thread worker;
    void serve(int fd)
    {
        timeval timeout{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        std::string request;
        size_t end = std::string::npos;
        char buffer[4096];
        while (request.size() < 131072 && (end = request.find("\r\n\r\n")) == std::string::npos)
        {
            auto n = recv(fd, buffer, sizeof(buffer), 0);
            if (n <= 0)
            {
                return;
            }
            request.append(buffer, static_cast<size_t>(n));
        }
        if (end == std::string::npos)
        {
            respond(fd, 413);
            return;
        }
        auto header = request.substr(0, end);
        if ((header + "\r\n").find("\r\nAuthorization: Bearer " + token + "\r\n")
            == std::string::npos)
        {
            respond(fd, 401);
            return;
        }
        auto line_end = header.find("\r\n");
        auto line = header.substr(0, line_end);
        if (line == "GET /people HTTP/1.1")
        {
            const char* path = "/run/rk3576-monitor/people.json";
            struct stat st{};
            timespec now{};
            clock_gettime(CLOCK_REALTIME, &now);
            if (stat(path, &st) == 0 && st.st_size > 0 && st.st_size < 16384)
            {
                const auto age = (now.tv_sec - st.st_mtim.tv_sec) * 1000
                               + (now.tv_nsec - st.st_mtim.tv_nsec) / 1000000;
                std::ifstream input(path);
                std::string data;
                if (age >= 0 && age <= 350 && std::getline(input, data))
                {
                    respond(fd, 200, data);
                    return;
                }
            }
            respond(fd, 503);
            return;
        }
        const char* direct = "/run/rk3576-srt/direct";
        static std::string local_key;
        if (line == "POST /direct-stop HTTP/1.1") {
            long long until;
            int profile;
            std::string active;
            if (!(std::ifstream(direct)>>until>>profile>>active &&
                  until>g_get_monotonic_time() && !local_key.empty() && active==local_key))
                unlink(direct);
            respond(fd,204);
            return;
        }
        for(int height : {720,1080,2160}) {
            if (line != "POST /direct-" + std::to_string(height) + " HTTP/1.1") continue;
            std::string prefix = "\r\nX-Direct-Key: ";
            auto pos = header.find(prefix);
            if(pos==std::string::npos) { respond(fd,400); return; }
            pos+=prefix.size();
            auto key=header.substr(pos,header.find("\r\n",pos)-pos);
            if(key.size()!=48 || key.find_first_not_of("0123456789abcdef")!=std::string::npos) {
                respond(fd,400); return;
            }
            auto now=g_get_monotonic_time();
            const bool offline=header.find("\r\nX-Offline: 1\r\n")!=std::string::npos;
            if(offline){
                long long expiry=0;
                std::string old;
                int previous;
                if((std::ifstream("/run/rk3576-srt/uplink")>>expiry && expiry>now) ||
                   (std::ifstream(direct)>>expiry>>previous>>old && expiry>now && old!=local_key && (old!=key || previous!=height))){
                    respond(fd,423);return;
                }
                local_key=key;
            }else local_key.clear();
            const char* temp="/run/rk3576-srt/direct.new";
            std::ofstream out(temp);
            out << now+12*G_USEC_PER_SEC << ' ' << height << ' ' << key;
            const std::string field="\r\nX-K7-Feedback: ";
            auto at=header.find(field);
            if(at!=std::string::npos){
                at+=field.size();
                auto value=header.substr(at,header.find("\r\n",at)-at);
                if(value.size()<=15 && value.find_first_not_of("0123456789a")==std::string::npos)
                    out<<' '<<value;
            }
            out.close();
            if(!out || std::rename(temp,direct)) { respond(fd,503); return; }
            unlink("/run/rk3576-srt/uplink");
            long long when, blocks;
            int profile, peers;
            std::string epoch;
            std::ifstream state("/run/rk3576-srt/ready");
            bool ready = (state >> when >> profile >> peers >> blocks >> epoch)
                && profile==height && epoch==key && when<=now && when>now-700000 && blocks>0;
            int queue=0,retry=0,kbps=0,pressure=0,ddr=-1;
            state>>queue>>retry>>kbps>>pressure;
            if(!(std::ifstream("/sys/class/devfreq/dmc/load")>>ddr))ddr=-1;
            static unsigned long long prev=0,rest=0;
            static int busy=-1;
            std::string label;
            unsigned long long u,n,s,id,w,h,q,steal;
            if(std::ifstream("/proc/stat")>>label>>u>>n>>s>>id>>w>>h>>q>>steal){
                auto ticks=u+n+s+id+w+h+q+steal;
                if(ticks>prev+80){
                    if(prev && id+w>=rest && id+w-rest<=ticks-prev)
                        busy=100-int(100*(id+w-rest)/(ticks-prev));
                    prev=ticks;
                    rest=id+w;
                }
            }
            respond(fd,200,ready ? "{\"ready\":true,\"lan\":\""+local_watch::lan()+"\",\"cpu\":"+std::to_string(busy)
                +",\"ddr\":"+std::to_string(ddr)+",\"pressure\":"+std::to_string(pressure)
                +",\"kbps\":"+std::to_string(kbps)+"}" : "{\"ready\":false}");
            return;
        }
        if(line=="POST /publish-shared HTTP/1.1" || line=="POST /publish-lease HTTP/1.1")
            unlink(direct);
        if (line == "POST /publish-shared HTTP/1.1")
        {
            respond(fd, renew("shared", 12) && renew("uplink", 12) ? 204 : 503);
            return;
        }
        if (line == "POST /publish-lease HTTP/1.1")
        {
            respond(fd, renew("uplink", 12) ? 204 : 503);
            return;
        }
        respond(fd, 404);
    }
};

SrtControl::SrtControl(const char* file)
    : impl_(std::make_unique<Impl>())
{
    std::ifstream input(file);
    if (!std::getline(input, impl_->token) || impl_->token.size() < 24)
    {
        throw std::runtime_error("SRT token missing");
    }
    impl_->listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int reuse = 1;
    setsockopt(impl_->listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(19880);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(impl_->listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))
        || listen(impl_->listener, 4))
    {
        throw std::runtime_error("SRT signaling listener unavailable");
    }
    impl_->worker = std::thread(
        [p = impl_.get()]
        {
            while (!p->stop)
            {
                pollfd event{p->listener, POLLIN, 0};
                if (poll(&event, 1, 1000) <= 0)
                {
                    continue;
                }
                int fd = accept4(p->listener, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd < 0)
                {
                    continue;
                }
                try
                {
                    p->serve(fd);
                }
                catch (const std::exception&)
                {
                    respond(fd, 500);
                }
                close(fd);
            }

            p->count = 0;
        });
}

SrtControl::~SrtControl()
{
    impl_->stop = true;
    shutdown(impl_->listener, SHUT_RDWR);
    close(impl_->listener);
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}

unsigned SrtControl::clients() const
{
    return impl_->count;
}
} // namespace rkrobot
