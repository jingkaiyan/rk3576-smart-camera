#include "roi_capture_policy.hpp"
#include <iostream>
#include <stdexcept>

void require(bool ok, const char* message)
{
    if (!ok)
    {
        throw std::runtime_error(message);
    }
}

int main()
{
    try
    {
        rkrobot::RoiCapturePolicy policy;
        require(!policy.evaluate(1, true, false, 1000), "Default captured an entry");
        policy.arm(true, 1);
        require(!policy.evaluate(1, true, false, 1000), "Arming replayed old entry");
        require(policy.evaluate(2, true, false, 1000), "Fresh entry rejected");
        require(!policy.evaluate(3, true, false, 2000), "Pending capture accepted another");
        policy.finish(true);
        require(!policy.evaluate(3, true, false, 12000), "Busy event was replayed");
        require(!policy.evaluate(4, true, true, 12000), "Busy guard failed");
        require(!policy.evaluate(5, false, false, 12000), "Unavailable input captured");
        require(!policy.evaluate(6, true, false, 5000), "Cooldown guard failed");
        require(!policy.evaluate(6, true, false, 12000), "Cooling event was replayed");
        require(policy.evaluate(7, true, false, 11000), "Cooldown boundary rejected");
        policy.arm(false, 7);
        policy.finish(false);
        require(policy.snapshot().failed == 1 && !policy.snapshot().pending,
                "Disabled pending outcome was lost");
        policy.arm(true, 7);
        require(!policy.evaluate(8, true, false, 12000), "Rearm bypassed cooldown");
        require(!policy.evaluate(9, true, false, 1000), "Backward clock bypassed cooldown");
        auto entry = std::uint64_t{10};
        for (std::uint64_t attempt = 2; attempt < policy.session_limit; ++attempt)
        {
            require(policy.evaluate(entry++, true, false, 11000 + attempt * 10000),
                    "Capture before limit rejected");
            policy.finish(true);
        }
        require(!policy.evaluate(entry++, true, false, 999999), "Session limit bypassed");
        policy.arm(false, entry);
        policy.arm(true, entry);
        require(!policy.evaluate(++entry, true, false, 1009999), "Rearm reset session limit");
        require(policy.snapshot().attempted == policy.session_limit,
                "Attempt count exceeded limit");
        require(!policy.evaluate(0, true, false, 1019999) && !policy.snapshot().enabled,
                "Regressed event source remained armed");
        std::cout << "PASS opt-in, no replay, cooldown, busy, pending, failure and session cap\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
