// Read-only Linux process and DMA-BUF accounting. One JSON record per sample.
#include <chrono>
#include <cstdint>
#include <dirent.h>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <cerrno>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

namespace {
using U = std::uint64_t;
using Fields = std::map<std::string,std::string>;

Fields fields(const std::string& path)
{
    std::ifstream in(path);
    Fields out;
    std::string line;
    while (std::getline(in,line)) {
        const auto sep = line.find(':');
        if (sep == std::string::npos) continue;
        std::istringstream value(line.substr(sep+1));
        value >> out[line.substr(0,sep)];
    }
    return out;
}

std::string number(const std::string& s)
{
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
        return "null";
    return std::to_string(std::stoull(s));
}

struct Stats {
    U fds{}, unreadable{}, dma_fds{};
    std::map<std::string,U> objects;
    bool complete = true;

    void observe(Fields& info)
    {
        ++fds;
        if (info.empty()) { ++unreadable; complete=false; return; }
        if (!info.count("exp_name")) return;
        ++dma_fds;
        if (number(info["ino"])=="null" || number(info["size"])=="null") {
            complete=false;
            return;
        }
        auto result=objects.emplace(info["ino"],std::stoull(info["size"]));
        if (result.first->second!=std::stoull(info["size"])) complete=false;
    }
    std::string bytes() const
    {
        // No matching fdinfo cannot distinguish unsupported reporting from zero.
        if (!complete || !dma_fds) return "null";
        U sum=0;
        for (auto& item: objects) sum+=item.second;
        return std::to_string(sum);
    }
};

struct Faults { std::string minor, major; };
std::string start_time(const std::string& base, Faults* faults=nullptr)
{
    std::ifstream input(base+"/stat");
    std::string line, part;
    std::getline(input,line,'\0');
    const auto pos=line.rfind(')');
    if (pos==std::string::npos) throw std::runtime_error("Cannot read process identity");
    std::istringstream rest(line.substr(pos+1));
    for (int i=3; i<=22; ++i) {
        if (!(rest>>part)) throw std::runtime_error("Incomplete process stat");
        if (faults && i==10) faults->minor=number(part);
        if (faults && i==12) faults->major=number(part);
    }
    return number(part);
}

struct CloseDir { void operator()(DIR* d) const { closedir(d); } };

Stats scan(const std::string& base, bool self, std::ostringstream* refs)
{
    const auto path=base+"/fdinfo";
    std::unique_ptr<DIR,CloseDir> dir(opendir(path.c_str()));
    if (!dir) throw std::runtime_error("Cannot open process fdinfo");
    Stats stats;
    while (true) {
        errno=0;
        auto* item=readdir(dir.get());
        if (!item) {
            if (errno) throw std::runtime_error("Cannot enumerate descriptors");
            break;
        }
        std::string fd=item->d_name;
        if (fd.front()=='.' || (self && fd==std::to_string(dirfd(dir.get())))) continue;
        auto info=fields(path+"/"+fd);
        stats.observe(info);
        if (refs && info.count("exp_name")) {
            if (stats.dma_fds>1) *refs << ',';
            *refs << "{\"fd\":" << number(fd) << ",\"inode\":" << number(info["ino"])
                  << ",\"bytes\":" << number(info["size"]) << '}';
        }
    }
    return stats;
}

std::string pressure(const std::string& root)
{
    std::ifstream psi(root+"/pressure/memory");
    std::string line;
    while (std::getline(psi,line)) {
        const auto pos=line.find("total=");
        if (line.find("some ")==0 && pos!=std::string::npos)
            return number(line.substr(pos+6));
    }
    return "null";
}

std::string snapshot(const std::string& root, std::map<unsigned,std::string>& pids, bool detail)
{
    using namespace std::chrono;
    const auto now=duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    auto memory=fields(root+"/meminfo");
    Stats all;
    std::ostringstream out;
    out << "{\"monotonic_ms\":" << now
        << ",\"mem_available_kib\":" << number(memory["MemAvailable"])
        << ",\"cma_free_kib\":" << number(memory["CmaFree"])
        << ",\"slab_kib\":" << number(memory["Slab"])
        << ",\"psi_some_total_us\":" << pressure(root) << ",\"processes\":[";
    bool first=true;
    for (auto& [pid,identity]:pids) {
        auto base=root+"/"+std::to_string(pid);
        if (identity.empty()) identity=start_time(base);
        if (identity=="null" || start_time(base)!=identity)
            throw std::runtime_error("PID changed between samples");
        auto status=fields(base+"/status"), rollup=fields(base+"/smaps_rollup");
        std::ostringstream refs;
        auto s=scan(base,pid==unsigned(getpid()),detail?&refs:nullptr);
        Faults faults;
        if (start_time(base,&faults)!=identity) throw std::runtime_error("PID changed during snapshot");
        all.complete &= s.complete;
        all.dma_fds+=s.dma_fds;
        for (auto& [ino,bytes]:s.objects) {
            auto result=all.objects.emplace(ino,bytes);
            if (result.first->second!=bytes) all.complete=false;
        }
        if (!first) out << ',';
        first=false;
        out << "{\"pid\":" << pid << ",\"start_ticks\":" << identity
            << ",\"rss_kib\":" << number(status["VmRSS"])
            << ",\"pss_kib\":" << number(rollup["Pss"])
            << ",\"fd_count\":" << s.fds << ",\"unreadable\":" << s.unreadable
            << ",\"dmabuf_fd_seen\":" << s.dma_fds
            << ",\"dmabuf_bytes\":" << s.bytes()
            << ",\"minor_faults\":" << faults.minor << ",\"major_faults\":" << faults.major;
        if (detail) out << ",\"dmabuf_refs\":[" << refs.str() << ']';
        out << '}';
    }
    out << "],\"unique_dmabuf_seen\":" << all.objects.size()
        << ",\"unique_dmabuf_bytes\":" << all.bytes() << '}';
    return out.str();
}

unsigned arg(const std::string& s)
{
    if (number(s)=="null" || !std::stoull(s) || std::stoull(s)>2147483647)
        throw std::invalid_argument("Expected a positive integer");
    return static_cast<unsigned>(std::stoull(s));
}
} // namespace

int main(int argc, char** argv)
{
    try {
        std::string root="/proc";
        bool detail=false;
        unsigned count=1, interval=1000;
        std::map<unsigned,std::string> pids;
        for (int i=1;i<argc;++i) {
            std::string option=argv[i];
            if (option=="--help") {
                std::cout<<"rkcam-memstat [--objects] [--pid PID ...] [--samples N] [--interval-ms N]\n";
                return 0;
            }
            if (option=="--objects") { detail=true; continue; }
            if (++i>=argc) throw std::invalid_argument("Missing value");
            if (option=="--pid") pids.emplace(arg(argv[i]),"");
            else if (option=="--samples") count=arg(argv[i]);
            else if (option=="--interval-ms") interval=arg(argv[i]);
            else if (option=="--proc-root") root=argv[i];
            else throw std::invalid_argument("Unknown option");
        }
        if (pids.empty()) pids.emplace(getpid(),"");
        for (unsigned i=0;i<count;++i) {
            if (i) std::this_thread::sleep_for(std::chrono::milliseconds(interval));
            std::cout<<snapshot(root,pids,detail)<<std::endl;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr<<"rkcam-memstat: "<<error.what()<<'\n';
        return 1;
    }
}
