#include "network_recovery.hpp"

namespace rkrobot
{
void NetworkRecovery::begin()
{
    cancel();
    enabled_ = true;
    retries_ = 0;
    outage_.reset();
}

void NetworkRecovery::cancel()
{
    enabled_ = waiting_ = false;
    ++generation_;
}

bool NetworkRecovery::schedule(Clock::time_point now)
{
    if (!enabled_ || waiting_)
    {
        return false;
    }
    if (!outage_)
    {
        outage_ = now;
    }
    if (retries_ >= 5 || now - *outage_ >= std::chrono::seconds(12))
    {
        cancel();
        return false;
    }
    // Five bounded attempts span 9.3 seconds: 300, 600, 1200, 2400, 4800 ms.
    next_ = now + std::chrono::milliseconds(300u << retries_++);
    ++generation_;
    waiting_ = true;
    return true;
}

bool NetworkRecovery::take_retry(Clock::time_point now)
{
    if (!enabled_ || !waiting_ || now < next_)
    {
        return false;
    }
    // Scheduling stops after the outage budget; no late wake-up starts a new source.
    if (now - *outage_ >= std::chrono::seconds(12))
    {
        return false;
    }
    waiting_ = false;
    return true;
}

void NetworkRecovery::progressed()
{
    if (enabled_ && !waiting_)
    {
        outage_.reset();
    }
}

bool NetworkRecovery::expired(Clock::time_point now) const
{
    return enabled_ && outage_ && now - *outage_ >= std::chrono::seconds(12);
}
} // namespace rkrobot
