#include "network_recovery.hpp"
#include <cstdlib>
#include <iostream>

namespace
{
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        std::cerr << detail << '\n';
        std::exit(1);
    }
}
} // namespace

int main()
{
    using namespace std::chrono;
    rkrobot::NetworkRecovery plan;
    const auto now = rkrobot::NetworkRecovery::Clock::time_point{};
    require(!plan.schedule(now), "disabled plan cannot start recovery");
    plan.begin();
    const auto initial = plan.generation();
    require(plan.schedule(now) && plan.retries() == 1 && plan.generation() > initial,
            "first retry invalidates generation");
    require(!plan.schedule(now), "one pending retry only");
    require(!plan.take_retry(now + milliseconds(299)), "first backoff");
    require(plan.take_retry(now + milliseconds(300)), "first due retry");
    plan.progressed();
    require(!plan.expired(now + seconds(60)), "valid progress clears outage deadline");
    require(plan.schedule(now + seconds(60)) && plan.retries() == 2,
            "success does not replenish count");
    require(!plan.take_retry(now + seconds(60) + milliseconds(599)), "second backoff");
    require(plan.take_retry(now + seconds(60) + milliseconds(600)), "second due retry");
    require(plan.schedule(now + seconds(61)) && plan.retries() == 3,
            "third retry remains within outage budget");
    require(!plan.take_retry(now + seconds(61) + milliseconds(1199)), "third backoff");
    require(plan.take_retry(now + seconds(61) + milliseconds(1200)), "third due retry");
    require(plan.schedule(now + seconds(63)) && plan.retries() == 4,
            "fourth retry remains within outage budget");
    require(!plan.take_retry(now + seconds(63) + milliseconds(2399)), "fourth backoff");
    require(plan.take_retry(now + seconds(63) + milliseconds(2400)), "fourth due retry");
    require(plan.schedule(now + seconds(66)) && plan.retries() == 5,
            "fifth retry remains within outage budget");
    require(!plan.take_retry(now + seconds(66) + milliseconds(4799)), "fifth backoff");
    require(plan.take_retry(now + seconds(66) + milliseconds(4800)), "fifth due retry");
    require(!plan.schedule(now + seconds(72)), "retry budget is finite");
    plan.begin();
    require(plan.schedule(now), "new explicit request resets retry budget");
    require(plan.expired(now + seconds(12)) && !plan.take_retry(now + seconds(12)),
            "late polling cannot restart expired task");
    const auto old = plan.generation();
    plan.cancel();
    require(plan.generation() > old && !plan.waiting() && !plan.take_retry(now + seconds(20)),
            "cancel invalidates waiting generation");
    require(!plan.schedule(now + seconds(20)), "cancel cannot rearm itself");
    std::cout << "Network recovery budget contracts passed\n";
}
