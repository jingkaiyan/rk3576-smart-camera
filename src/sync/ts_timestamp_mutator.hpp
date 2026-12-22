#pragma once
#include <cstddef>
#include <cstdint>

namespace rkrobot
{
struct TsMutationSnapshot
{
    std::uint64_t video_pes{}, invalid_blocks{}, unsupported_headers{};
    std::uint64_t before_pts{}, after_pts{};
    bool injected{false};
};

// Test fixture only: changes one complete MPEG-2 video PES timestamp header.
// PCR, continuity counters, elementary payload and GstBuffer metadata are untouched.
class TsTimestampMutator
{
  public:
    TsTimestampMutator(int jump_ms, unsigned after_video_pes = 60, std::uint16_t video_pid = 256);
    bool process(std::uint8_t* bytes, std::size_t size);

    TsMutationSnapshot snapshot() const
    {
        return stats_;
    }

  private:
    int jump_ms_;
    unsigned after_video_pes_;
    std::uint16_t video_pid_;
    TsMutationSnapshot stats_;
};
} // namespace rkrobot
