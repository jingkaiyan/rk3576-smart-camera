#include "ts_timestamp_mutator.hpp"
#include <stdexcept>

namespace rkrobot
{
namespace
{
constexpr std::uint64_t pts_mask = (std::uint64_t{1} << 33) - 1;

bool valid_timestamp(const std::uint8_t* field, unsigned prefix)
{
    return static_cast<unsigned>(field[0] >> 4) == prefix && (field[0] & 1) && (field[2] & 1)
           && (field[4] & 1);
}

std::uint64_t read_pts(const std::uint8_t* field)
{
    return (std::uint64_t{(field[0] >> 1) & 7u} << 30) | (std::uint64_t{field[1]} << 22)
           | (static_cast<std::uint64_t>(field[2] >> 1) << 15) | (std::uint64_t{field[3]} << 7)
           | (field[4] >> 1);
}

void write_pts(std::uint8_t* field, std::uint64_t value)
{
    field[0] = static_cast<std::uint8_t>((field[0] & 0xf0) | ((value >> 29) & 0x0e) | 1);
    field[1] = static_cast<std::uint8_t>(value >> 22);
    field[2] = static_cast<std::uint8_t>(((value >> 14) & 0xfe) | 1);
    field[3] = static_cast<std::uint8_t>(value >> 7);
    field[4] = static_cast<std::uint8_t>(((value << 1) & 0xfe) | 1);
}
} // namespace

TsTimestampMutator::TsTimestampMutator(int jump_ms,
                                       unsigned after_video_pes,
                                       std::uint16_t video_pid)
    : jump_ms_(jump_ms),
      after_video_pes_(after_video_pes),
      video_pid_(video_pid)
{
    if (jump_ms < -5000 || jump_ms > 5000 || after_video_pes == 0 || after_video_pes > 600
        || video_pid >= 8191)
    {
        throw std::invalid_argument("Invalid controlled TS mutation settings");
    }
}

bool TsTimestampMutator::process(std::uint8_t* bytes, std::size_t size)
{
    if (!bytes || size % 188)
    {
        ++stats_.invalid_blocks;
        return false;
    }
    for (std::size_t offset = 0; offset < size; offset += 188)
    {
        auto* packet = bytes + offset;
        if (packet[0] != 0x47)
        {
            ++stats_.invalid_blocks;
            return false;
        }
        const unsigned pid = ((packet[1] & 0x1f) << 8) | packet[2];
        if (pid != video_pid_ || !(packet[1] & 0x40) || (packet[1] & 0x80) || (packet[3] & 0xc0))
        {
            continue;
        }
        const auto control = (packet[3] >> 4) & 3;
        if (control != 1 && control != 3)
        {
            continue;
        }
        std::size_t start = 4;
        if (control == 3)
        {
            start += 1 + packet[4];
        }
        if (start + 9 > 188)
        {
            ++stats_.unsupported_headers;
            continue;
        }
        auto* pes = packet + start;
        const unsigned flags = pes[7] >> 6;
        const unsigned required = flags == 3 ? 10 : 5;
        if (pes[0] || pes[1] || pes[2] != 1 || (pes[3] & 0xf0) != 0xe0 || (pes[6] & 0xf0) != 0x80
            || (pes[7] & 2) || (flags != 2 && flags != 3)
            || static_cast<unsigned>(pes[8]) < required || start + 9 + pes[8] > 188
            || !valid_timestamp(pes + 9, flags) || (flags == 3 && !valid_timestamp(pes + 14, 1)))
        {
            ++stats_.unsupported_headers;
            continue;
        }
        ++stats_.video_pes;
        if (!stats_.injected && jump_ms_ && stats_.video_pes == after_video_pes_)
        {
            const auto delta = static_cast<std::int64_t>(jump_ms_) * 90;
            stats_.before_pts = read_pts(pes + 9);
            stats_.after_pts = (stats_.before_pts + delta) & pts_mask;
            write_pts(pes + 9, stats_.after_pts);
            if (flags == 3)
            {
                write_pts(pes + 14, (read_pts(pes + 14) + delta) & pts_mask);
            }
            stats_.injected = true;
        }
    }
    return true;
}
} // namespace rkrobot
