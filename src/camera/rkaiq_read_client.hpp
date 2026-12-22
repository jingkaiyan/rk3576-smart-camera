#pragma once
#include <cstdint>
#include <memory>
#include <string>

namespace rkrobot
{
enum class IspReadQuery
{
    Version,
    WorkMode,
    Scene,
    Exposure,
    WhiteBalanceMode,
    WhiteBalanceGain,
    WhiteBalanceResult,
    BayerNoiseReduction,
    LumaNoiseReduction,
    ChromaNoiseReduction,
    Sharpness,
    ColorSpace,
    ColorCorrection,
    LensShading
};

IspReadQuery parse_isp_read_query(const std::string& name);
const char* isp_read_query_name(IspReadQuery query);
const char* isp_read_query_path(IspReadQuery query);

struct IspReadReply
{
    IspReadQuery query;
    std::uint32_t sequence{};
    std::uint32_t vendor_status{}; // 0xff00 is a vendor sentinel, not API success.
    std::string note;
    std::string json_payload; // Opaque vendor JSON: caller must validate its schema/value.
    double elapsed_ms{};
};

// Verified RKAIQ 6.3 READ framing: never creates an AIQ context or sends WRITE.
// One batch/control owner/thread. The absolute timeout includes connect + all reads;
// construct a fresh client for each batch. Observations are not an atomic frame snapshot.
class RkaiqReadClient
{
  public:
    explicit RkaiqReadClient(const std::string& socket_path, unsigned timeout_ms = 6000);
    ~RkaiqReadClient();
    RkaiqReadClient(const RkaiqReadClient&) = delete;
    RkaiqReadClient& operator=(const RkaiqReadClient&) = delete;
    IspReadReply read(IspReadQuery query);
    int peer_pid() const;
    unsigned peer_uid() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
