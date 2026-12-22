#include "bounded_frame_queue.hpp"
#include <array>
#include <memory>
#include <stdexcept>
#include <iostream>

namespace
{
void check(bool value, const char* detail)
{
    if (!value)
    {
        throw std::runtime_error(detail);
    }
}

struct Lease
{
    unsigned id;
    std::array<unsigned, 6>& released;

    Lease(unsigned value, std::array<unsigned, 6>& counts)
        : id(value),
          released(counts)
    {
    }

    ~Lease()
    {
        ++released[id];
    }
};
} // namespace

int main()
{
    try
    {
        std::array<unsigned, 6> released{};
        auto make = [&](unsigned id)
        {
            return std::make_unique<Lease>(id, released);
        };
        rkrobot::BoundedFrameQueue<std::unique_ptr<Lease>, 2> queue;
        // Two arrivals followed by two display opportunities: retain both,
        // rather than replace the first and repeat the second on screen.
        check(!queue.push(make(1)) && !queue.push(make(2)), "Burst should fit");
        auto active = queue.take();
        check(active->id == 1 && queue.take()->id == 2, "Burst order/continuity");
        check(released[1] == 0 && released[2] == 1, "Active lease must stay owned");
        check(!queue.push(make(3)) && !queue.push(make(4)), "Queue capacity");
        check(queue.push(make(5)), "Overflow must be observable");
        check(released[3] == 1 && released[1] == 0, "Overflow cannot retire scanout");
        check(queue.take()->id == 4, "Discard only oldest pending frame");
        queue.clear();
        check(queue.empty() && released[5] == 1, "Clear must release pending ownership");
        active.reset();
        for (unsigned id = 1; id <= 5; ++id)
        {
            check(released[id] == 1, "Every lease must retire exactly once");
        }
        bool rejected = false;
        try
        {
            queue.take();
        }
        catch (const std::logic_error&)
        {
            rejected = true;
        }
        check(rejected, "Empty take must fail");
        std::cout << "Burst continuity, overflow and lease retirement passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
