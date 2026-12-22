#include "dma_lease_table.hpp"
#include <cassert>
#include <iostream>
#include <memory>
#include <sys/socket.h>
#include <unistd.h>
using namespace rkrobot::dmaipc;
using Ref = std::shared_ptr<int>;
using Table = LeaseTable<Ref>;

static Packet wire_ack(Packet p)
{
    int fd[2];
    assert(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fd));
    p.kind = Kind::Release;
    rkrobot::dmaipc::send(fd[0], p);
    Packet received;
    int extra = -1;
    assert(receive(fd[1], received, extra) == Receive::Message && extra == -1);
    close(fd[0]);
    close(fd[1]);
    return received;
}

int main()
{
    Table display(8, 17), encoder(8, 17), stranger(8, 17);
    Packet f;
    f.kind = Kind::Frame;
    f.generation = 17;
    f.slot = 7;
    f.sequence = UINT32_MAX;
    f.token = 1;
    Ref sample = std::make_shared<int>(1);
    std::weak_ptr<int> watch = sample;
    display.hold(f, sample, 0);
    encoder.hold(f, sample, 1);
    sample.reset();
    auto ack = wire_ack(f);
    assert(stranger.acknowledge(ack) == AckResult::Invalid);
    assert(display.acknowledge(ack) == AckResult::Accepted);
    assert(display.acknowledge(ack) == AckResult::Duplicate);
    assert(!watch.expired() && display.empty() && encoder.size() == 1);
    auto bad = ack;
    bad.slot = 8;
    assert(encoder.acknowledge(bad) == AckResult::Invalid);
    bad = ack;
    bad.sequence = 0;
    assert(encoder.acknowledge(bad) == AckResult::Invalid);
    bad = ack;
    ++bad.token;
    assert(encoder.acknowledge(bad) == AckResult::Invalid);
    bad = ack;
    --bad.generation;
    assert(encoder.acknowledge(bad) == AckResult::Stale);
    assert(!encoder.overdue(1000001, 1000000));
    assert(encoder.overdue(1000002, 1000000) && !watch.expired());
    bool rejected = false;
    try { encoder.hold(f, std::make_shared<int>(2), 0); }
    catch (const std::logic_error&) { rejected = true; }
    assert(rejected && !watch.expired());
    assert(encoder.acknowledge(ack) == AckResult::Accepted && watch.expired());

    f.sequence = 0;
    ++f.token;
    encoder.hold(f, std::make_shared<int>(2), 3);
    assert(encoder.acknowledge(ack) == AckResult::Stale && encoder.size() == 1);
    assert(encoder.acknowledge(wire_ack(f)) == AckResult::Accepted);

    {
        Table detached(8, 17);
        sample = std::make_shared<int>(3);
        watch = sample;
        detached.hold(f, std::move(sample), 4);
        detached.freeze();
        assert(detached.acknowledge(wire_ack(f)) == AckResult::Invalid);
        assert(!watch.expired());
    }
    assert(watch.expired());
    for (unsigned capacity : {8,10,12}) {
        Table a(capacity,17), b(capacity,17);
        for (unsigned i=0; i<100000; ++i) {
            f.slot = i % capacity;
            f.sequence = i;
            ++f.token;
            sample = std::make_shared<int>(4);
            watch = sample;
            a.hold(f, sample, i);
            b.hold(f, std::move(sample), i);
            auto current = f;
            current.kind = Kind::Release;
            Table& first = i%2 ? a : b;
            Table& last = i%2 ? b : a;
            assert(first.acknowledge(current) == AckResult::Accepted);
            assert(!watch.expired());
            assert(last.acknowledge(current) == AckResult::Accepted);
            assert(watch.expired() && a.empty() && b.empty());
        }
    }
    std::cout << "frames=300000 leases=600000 outstanding=0\n";
}
