#include "input_timestamp_guard.hpp"
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        using rkrobot::InputTimestampGuard;
        using rkrobot::TimestampFault;
        InputTimestampGuard healthy;
        require(healthy.observe(false, 0, true) == TimestampFault::None,
                "initial video DISCONT must establish an epoch");
        require(healthy.observe(true, 120000000, true) == TimestampFault::None,
                "tracks must have independent initial PTS");
        require(healthy.observe(false, 33333333, false) == TimestampFault::None
                    && healthy.observe(true, 141333333, false) == TimestampFault::None,
                "healthy timestamp progress rejected");
        for (const auto expected : {TimestampFault::Missing,
                                    TimestampFault::Duplicate,
                                    TimestampFault::Backward,
                                    TimestampFault::ForwardJump,
                                    TimestampFault::Discontinuity})
        {
            InputTimestampGuard guard;
            guard.observe(false, 100000000, true);
            auto stamp = std::optional<std::int64_t>(200000000);
            if (expected == TimestampFault::Missing)
            {
                stamp.reset();
            }
            if (expected == TimestampFault::Duplicate)
            {
                stamp = 100000000;
            }
            if (expected == TimestampFault::Backward)
            {
                stamp = 99000000;
            }
            if (expected == TimestampFault::ForwardJump)
            {
                stamp = 3100000000LL;
            }
            require(guard.observe(false, stamp, expected == TimestampFault::Discontinuity)
                        == expected,
                    "timestamp fault was not detected");
            require(guard.observe(true, 0, true) == expected && guard.rejected() == 2,
                    "fault must remain latched across both tracks");
        }
        std::cout << "Input timestamp guard contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
