#include <sstream>
static void live_capture() {
    const std::string base="/proc/asound/rockchipes8388/pcm0c/sub0/";
    auto read=[](const std::string& file){
        std::ifstream input(file);
        std::ostringstream text;
        text << input.rdbuf();
        return text.str();
    };
    auto status=[&](long& pid,long& hw,long& app) {
        auto text=read(base+"status");
        require(text.find("state: RUNNING")!=std::string::npos,"capture inactive");
        auto field=[&](const char* name){
            auto at=text.find(name);
            require(at!=std::string::npos,"missing PCM field");
            return std::stol(text.substr(text.find(':',at)+1));
        };
        pid=field("owner_pid"); hw=field("hw_ptr"); app=field("appl_ptr");
    };
    long pid,h,a,p2,h2,a2;
    status(pid,h,a);
    auto params=read(base+"hw_params");
    require(params.find("format: S16_LE\n")!=std::string::npos &&
            params.find("channels: 2\n")!=std::string::npos &&
            params.find("rate: 48000 ")!=std::string::npos &&
            params.find("access: RW_INTERLEAVED\n")!=std::string::npos,"active PCM format");
    struct stat actual{},expected{};
    require(!stat(("/proc/"+std::to_string(pid)+"/exe").c_str(),&actual) &&
            !stat("/opt/rk3576/bin/stream_service",&expected) &&
            actual.st_dev==expected.st_dev && actual.st_ino==expected.st_ino,"unexpected PCM owner");
    usleep(120000);
    status(p2,h2,a2);
    require(pid==p2 && h2>h && a2>a,"stalled PCM");
    puts("PASS active ES8388 owner, format and DMA/application progress");
}

