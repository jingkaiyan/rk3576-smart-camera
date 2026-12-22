#include "display_health.hpp"
#include <string>
#include <stdexcept>
#include <iostream>
using rkrobot::DisplayHealth;
using P = rkrobot::ObservedProcess;

void expect(const char* actual, const char* expected)
{
    if (std::string(actual) != expected)
    {
        throw std::runtime_error(expected);
    }
}

int main()
{
    try
    {
        DisplayHealth h("a");
        expect(h.observe(0, "a", P::Alive, 0), "Observing");
        expect(h.observe(1000, "a", P::Alive, 1), "MirrorProgressing");
        expect(h.observe(5999, "a", P::Alive, 1), "MirrorProgressing");
        expect(h.observe(6000, "a", P::Alive, 1), "MirrorStalled");
        expect(h.observe(6100, "a", P::Alive, 2), "MirrorProgressing");
        expect(h.observe(6200, "a", P::Alive, std::nullopt), "Unknown");
        expect(h.observe(6300, "a", P::Alive, 0), "CounterReset");
        expect(h.observe(6400, "a", P::Alive, 100), "CounterReset");
        DisplayHealth exit("a"), reuse("a"), reboot("a"), clock("a"), unknown("a");
        expect(exit.observe(0, "a", P::Exited, 3), "ProcessExited");
        expect(reuse.observe(0, "a", P::Reused, 3), "IdentityChanged");
        expect(reboot.observe(0, "b", P::Alive, 3), "BootChanged");
        expect(unknown.observe(0, "", P::Alive, 3), "Unknown");
        expect(unknown.observe(1, "a", P::Unknown, 3), "Unknown");
        clock.observe(5, "a", P::Alive, 3);
        expect(clock.observe(4, "a", P::Alive, 4), "ClockError");
        std::cout
            << "Display health: progress, stall, unknown, identity and clock contracts passed\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what();
        return 1;
    }
}
