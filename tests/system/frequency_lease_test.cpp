#include "frequency_lease.hpp"
#include <cassert>
#include <iostream>
#include <stdexcept>

using namespace rkrobot;

struct Port final : IFrequencyPort
{
    FrequencyState current{408000, 2208000, {408000, 1200000, 1608000, 2208000}};
    std::optional<FrequencyIntent> intent;
    std::string boot{"boot-one"};
    bool fail_save{}, fail_write{}, fail_clear{};
    unsigned writes{};

    FrequencyState read() override
    {
        return current;
    }

    void write_minimum(unsigned value) override
    {
        if (fail_write)
        {
            throw std::runtime_error("injected sysfs failure");
        }
        assert(intent); // Never write before a durable intent.
        current.minimum = value;
        ++writes;
    }

    std::string boot_id() override
    {
        return boot;
    }

    std::optional<FrequencyIntent> load() override
    {
        return intent;
    }

    void save(const FrequencyIntent& value) override
    {
        if (fail_save)
        {
            throw std::runtime_error("injected journal failure");
        }
        intent = value;
    }

    void clear() override
    {
        if (fail_clear)
        {
            throw std::runtime_error("injected clear failure");
        }
        intent.reset();
    }
};

template <typename Function> void throws(Function function)
{
    bool failed = false;
    try
    {
        function();
    }
    catch (const std::exception&)
    {
        failed = true;
    }
    assert(failed);
}

int main()
{
    const auto now = FrequencyClock::now();
    {
        Port port;
        FrequencyLease lease(port);
        lease.recover();
        assert(lease.renew(now) && port.current.minimum == 1200000 && port.writes == 1);
        assert(lease.renew(now + std::chrono::seconds(1)) && port.writes == 1);
        lease.tick(now + std::chrono::milliseconds(3499));
        assert(lease.active());
        lease.tick(now + std::chrono::milliseconds(3500));
        assert(!lease.active() && !port.intent && port.current.minimum == 408000);
    }
    {
        Port port;
        FrequencyLease lease(port);
        port.fail_save = true;
        throws(
            [&]
            {
                lease.renew(now);
            });
        assert(port.writes == 0);
        port.fail_save = false;
        port.fail_write = true;
        throws(
            [&]
            {
                lease.renew(now);
            });
        assert(port.intent && port.current.minimum == 408000);
        port.fail_write = false;
        FrequencyLease restarted(port);
        restarted.recover();
        assert(!port.intent && port.writes == 1);
    }
    {
        Port port;
        FrequencyLease lease(port);
        assert(lease.renew(now));
        port.fail_write = true;
        throws(
            [&]
            {
                lease.release();
            });
        assert(port.intent);
        port.fail_write = false;
        FrequencyLease restarted(port);
        restarted.recover();
        assert(!port.intent && port.current.minimum == 408000);
    }
    {
        Port port;
        FrequencyLease lease(port);
        assert(lease.renew(now));
        port.current.minimum = 1608000; // Another actor owns the new minimum.
        assert(!lease.renew(now + std::chrono::seconds(1)));
        assert(lease.state() == "ExternalChange" && port.current.minimum == 1608000);
        assert(!port.intent && !lease.renew(now + std::chrono::seconds(2)));
    }
    {
        Port port;
        port.current.minimum = 1608000;
        FrequencyLease lease(port);
        assert(lease.renew(now) && lease.state() == "Satisfied");
        lease.release();
        assert(port.writes == 0 && port.current.minimum == 1608000);
    }
    {
        Port port;
        FrequencyLease lease(port);
        assert(lease.renew(now));
        port.boot = "new-boot";
        port.current.minimum = 408000;
        FrequencyLease restarted(port);
        restarted.recover();
        assert(port.writes == 1 && !port.intent);
    }
    {
        Port port;
        port.current.maximum = 408000;
        FrequencyLease lease(port);
        assert(!lease.renew(now) && port.writes == 0 && !port.intent);
    }
    {
        Port port;
        FrequencyLease lease(port);
        assert(lease.renew(now));
        port.fail_clear = true;
        throws(
            [&]
            {
                lease.release();
            });
        assert(port.current.minimum == 408000 && port.intent);
        port.fail_clear = false;
        FrequencyLease restarted(port);
        restarted.recover();
        assert(!port.intent && port.writes == 3);
    }
    {
        Port port;
        port.current.minimum = 1608000;
        FrequencyLease lease(port);
        assert(lease.renew(now));
        port.current.minimum = 408000;
        assert(!lease.renew(now + std::chrono::seconds(1)));
        assert(lease.state() == "ExternalChange" && port.writes == 0);
    }
    std::cout << "PASS: TTL/renewal, write-ahead, crashes, partial failures, external owner, "
                 "boot boundary, existing higher floor and unsupported OPP\n";
}
