#pragma once
#include "dma_frame_ipc.hpp"
#include <stdexcept>
#include <utility>

namespace rkrobot::dmaipc
{
// One table per connected socket, mutated only by the capture owner.
// Empty -> held -> acknowledged. Detach freezes all entries until retirement
// is proven or capture has stopped. A deadline alone never drops a reference.
enum class AckResult { Accepted, Duplicate, Stale, Invalid };

template<class Ref>
class LeaseTable
{
    struct Slot
    {
        Packet frame{};
        Ref ref{};
        std::int64_t since{};
    };
    std::array<Slot, max_capture_buffer_count> slots_{};
    unsigned count_{};
    unsigned capacity_;
    std::uint64_t generation_;
    bool frozen_{};

public:
    LeaseTable(unsigned capacity, std::uint64_t generation)
        : capacity_(capacity), generation_(generation)
    {
        if (!generation || capacity < 3 || capacity > slots_.size())
            throw std::invalid_argument("Invalid DMA lease pool");
    }
    unsigned size() const { return count_; }
    bool empty() const { return !count_; }
    void freeze() { frozen_ = true; }

    void hold(const Packet& frame, Ref ref, std::int64_t now)
    {
        if (frozen_ || !ref || frame.kind != Kind::Frame || !frame.token ||
            frame.generation != generation_ || frame.slot >= capacity_)
            throw std::logic_error("Invalid DMA lease");
        auto& s = slots_[frame.slot];
        if (s.ref || frame.token <= s.frame.token)
            throw std::logic_error("DMA slot reused before retirement");
        s.frame = frame;
        s.ref = std::move(ref);
        s.since = now;
        ++count_;
    }

    AckResult acknowledge(const Packet& ack)
    {
        if (frozen_ || ack.kind != Kind::Release || !ack.token || ack.slot >= capacity_)
            return AckResult::Invalid;
        if (ack.generation != generation_) return AckResult::Stale;
        auto& s = slots_[ack.slot];
        if (ack.token < s.frame.token) return AckResult::Stale;
        if (ack.token != s.frame.token || ack.sequence != s.frame.sequence)
            return AckResult::Invalid;
        if (!s.ref) return AckResult::Duplicate;
        s.ref.reset();
        --count_;
        return AckResult::Accepted;
    }

    template<class F> void visit(F f) const
    {
        for (const auto& s : slots_)
            if (s.ref) f(s.frame, s.since);
    }
    bool overdue(std::int64_t now, std::int64_t timeout) const
    {
        for (const auto& s : slots_)
            if (s.ref && now - s.since > timeout) return true;
        return false;
    }
};
} // namespace rkrobot::dmaipc
