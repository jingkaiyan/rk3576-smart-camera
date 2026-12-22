#include "encoded_pool.hpp"
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

using namespace rkrobot;

static void require(bool value)
{
    if (!value)
    {
        throw std::runtime_error("Encoded pool assertion failed");
    }
}

int main()
{
    gst_init(nullptr, nullptr);
    auto name = "k7-test-" + std::to_string(getpid());
    int ready[2];
    require(socketpair(AF_UNIX, SOCK_STREAM, 0, ready) == 0);
    auto child = fork();
    if (child < 0)
    {
        return 1;
    }
    if (!child)
    {
        close(ready[1]);
        char signal;
        if (::read(ready[0], &signal, 1) != 1)
        {
            _exit(1);
        }
        EncodedReader stalled(name, true);
        if (write(ready[0], "r", 1) != 1)
        {
            _exit(1);
        }
        if (stalled.next(1000))
        {
            _exit(2);
        }
        auto* frame = stalled.next(1000);
        if (!frame || GST_BUFFER_PTS(frame) != 3)
        {
            _exit(2);
        }
        gst_buffer_unref(frame);
        // Terminate with another ticket still pinned.
        pollfd pending{ready[0], POLLIN, 0};
        if (poll(&pending, 1, 1000) != 1)
        {
            _exit(2);
        }
        _exit(3);
    }
    auto pool = std::make_unique<EncodedPool>(name);
    EncodedReader fast(name, true), slow(name, true);
    auto send = [&](unsigned n, bool key, unsigned bytes = 65536)
    {
        auto* frame = gst_buffer_new_allocate(nullptr, bytes, nullptr);
        gst_buffer_memset(frame, 0, n, bytes);
        GST_BUFFER_PTS(frame) = n;
        if (!key)
        {
            GST_BUFFER_FLAG_SET(frame, GST_BUFFER_FLAG_DELTA_UNIT);
        }
        pool->publish(frame, true);
        gst_buffer_unref(frame);
    };
    auto read = [&](EncodedReader& reader, unsigned n)
    {
        auto* frame = reader.next(200);
        require(frame && GST_BUFFER_PTS(frame) == n);
        require(gst_buffer_memcmp(frame, 65535, &n, 1) == 0);
        gst_buffer_unref(frame);
    };
    send(1, false);
    send(2, false);
    require(pool->needs_keyframe());
    require(!fast.next(100) && !slow.next(100));
    require(write(ready[1], "a", 1) == 1);
    char connected;
    require(::read(ready[1], &connected, 1) == 1);
    send(3, true);
    require(!pool->needs_keyframe());
    read(fast, 3);
    send(4, false);
    read(fast, 4);
    require(write(ready[1], "b", 1) == 1);
    int status{};
    require(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 3);
    close(ready[0]);
    close(ready[1]);
    for (unsigned i = 5; i < 100; ++i)
    {
        send(i, false);
        read(fast, i);
    }
    usleep(110000);
    for (int i = 0; i < 3; ++i)
    {
        require(!slow.next(100));
    }
    send(100, false);
    require(pool->needs_keyframe());
    read(fast, 100);
    require(!slow.next(0));
    send(101, true);
    require(!pool->needs_keyframe());
    read(slow, 101);
    read(fast, 101);
    send(102, true, 2097153);
    send(103, false);
    require(!fast.next(0));
    send(104, true);
    read(fast, 104);
    read(slow, 104);
    // Both remaining reader slots must be available after the child died.
    EncodedReader third(name, true), fourth(name, true);
    send(105, false);
    send(106, false);
    require(!third.next(100) && !fourth.next(100));
    send(107, true);
    read(third, 107);
    read(fourth, 107);
    for (unsigned i = 105; i <= 107; ++i)
    {
        read(fast, i);
        read(slow, i);
    }
    pool.reset();
    try
    {
        fast.next(10);
        return 1;
    }
    catch (const std::runtime_error&)
    {
    }
    std::cout << "PASS isolation, abrupt exit, slot reuse, stale frame, keyframe recovery, "
                 "oversize, shutdown\n";
}
