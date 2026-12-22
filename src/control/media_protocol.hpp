#pragma once
#include "media_control.hpp"
#include "media_recording.hpp"
#include "media_stream.hpp"
#include <string>

namespace rkrobot
{
}

namespace rkrobot::ipc
{
constexpr std::size_t max_payload = 65536;
enum class Kind
{
    Status,
    Start,
    Get,
    Cancel,
    Stop,
    Configure,
    Preview,
    Renew
};

struct Command
{
    Kind kind;
    std::string request_id, caller_instance, runtime_epoch;
    unsigned ttl_ms{5000};
    Spec spec;
    std::uint64_t task_id{}, revision{};
    bool enabled{false};
    unsigned lease_ms{0};
    std::uint64_t lease_sequence{};
    TaskKind task_kind{TaskKind::Media};
    std::string configuration_token{};
};

// Strict, bounded JSON DTO parsing; no pipeline strings, paths or shell payloads.
Command decode(const std::string&);
std::string rejection(const std::string& request_id, const std::string& code);
std::string dispatch(Controller&,
                     const Command&,
                     unsigned peer_uid,
                     Clock::time_point received,
                     IRecordingControl* recording = nullptr,
                     IStreamControl* streaming = nullptr,
                     SharedAudioSource* audio = nullptr);
} // namespace rkrobot::ipc
