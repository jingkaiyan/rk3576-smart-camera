#include "media_protocol.hpp"
#include <iostream>
#include <stdexcept>
using namespace rkrobot;
#define REQUIRE(x)                                                                                 \
    do                                                                                             \
    {                                                                                              \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)

struct Fake : IMediaPort
{
    unsigned starts{0};

    bool start(const Operation&, const Spec&) override
    {
        ++starts;
        return true;
    }

    void cancel(const Operation&) override
    {
    }
};

static bool rejects(const std::string& s)
{
    try
    {
        ipc::decode(s);
    }
    catch (const std::invalid_argument&)
    {
        return true;
    }
    return false;
}

int main()
{
    try
    {
        const std::string head =
            R"({"schema_version":1,"caller_instance_id":"test","request_id":"one","command_type":)";
        REQUIRE(ipc::decode(head + R"("status"})").kind == ipc::Kind::Status);
        for (
            const auto& suffix :
            {R"("status","unknown":0})",
             R"("status","schema_version":1})",
             R"("status","\u0073chema_version":1})",
             R"("status"} {})",
             R"("status","request_id":"a\u0000b"})",
             R"("status","request_id":3})",
             R"("configure","ttl_ms":1,"arguments":{"video_buffers":1,"audio_buffers":1}})",
             R"("start","ttl_ms":true,"arguments":{"video_buffers":1,"audio_buffers":1}})",
             R"("start","ttl_ms":5,"arguments":{"video_buffers":1,"video_buffers":2,"audio_buffers":1}})",
             R"("start","ttl_ms":5,"arguments":{"video_buffers":1,"audio_buffers":1,"pipeline":"bad"}})",
             R"("start","ttl_ms":0,"arguments":{"video_buffers":1,"audio_buffers":1}})",
             R"("start","ttl_ms":5,"arguments":{"video_buffers":-1,"audio_buffers":1}})"})
        {
            REQUIRE(rejects(head + suffix));
        }
        REQUIRE(rejects(std::string(65537, ' ')));
        std::string invalid_utf8 = head + "\"sta";
        invalid_utf8.push_back(static_cast<char>(0xff));
        invalid_utf8 += "tus\"}";
        REQUIRE(rejects(invalid_utf8));
        const auto device =
            ipc::decode(head + R"("start","ttl_ms":5000,"arguments":{"duration_ms":1000}})");
        REQUIRE(device.spec.duration_ms == 1000);
        REQUIRE(rejects(head + R"("start","ttl_ms":5000,"arguments":{"duration_ms":499}})"));
        REQUIRE(rejects(head + R"("start","ttl_ms":5000,"arguments":{"duration_ms":true}})"));
        REQUIRE(rejects(
            head
            + R"("start","ttl_ms":5000,"arguments":{"duration_ms":1000,"video_buffers":30}})"));
        const auto stop = ipc::decode(
            head + R"("stop","task_id":1,"runtime_epoch":"00000000-0000-0000-0000-000000000000"})");
        REQUIRE(stop.kind == ipc::Kind::Stop);
        REQUIRE(rejects(head + R"("stop","task_id":1})"));
        REQUIRE(rejects(
            head
            + R"("stop","task_id":1,"runtime_epoch":"00000000-0000-0000-0000-000000000000","arguments":{}})"));
        Fake media;
        Controller controller(media);
        REQUIRE(ipc::dispatch(controller, device, 1000, Clock::now()).find("InvalidArgument")
                != std::string::npos);
        REQUIRE(media.starts == 0);
        auto command = ipc::decode(
            head + R"("start","ttl_ms":1,"arguments":{"video_buffers":1,"audio_buffers":1}})");
        auto result =
            ipc::dispatch(controller, command, 1000, Clock::now() - std::chrono::seconds(1));
        REQUIRE(result.find("Failed") != std::string::npos && media.starts == 0);
        REQUIRE(controller.get(1)->error == Error::Deadline);
        REQUIRE(ipc::dispatch(controller, command, 1000, Clock::now()).find("\"replay\":true")
                != std::string::npos);
        command.spec.video_buffers = 2;
        REQUIRE(ipc::dispatch(controller, command, 1000, Clock::now()).find("Conflict")
                != std::string::npos);
        auto get = ipc::decode(
            head + R"("get","task_id":1,"runtime_epoch":"00000000-0000-0000-0000-000000000000"})");
        REQUIRE(ipc::dispatch(controller, get, 1000, Clock::now()).find("StaleEpoch")
                != std::string::npos);
        get.runtime_epoch = controller.epoch();
        REQUIRE(ipc::dispatch(controller, get, 1001, Clock::now()).find("NotFound")
                != std::string::npos);
        REQUIRE(ipc::dispatch(controller, get, 1000, Clock::now()).find("Failed")
                != std::string::npos);
        std::cout << "IPC protocol contract: PASS\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
