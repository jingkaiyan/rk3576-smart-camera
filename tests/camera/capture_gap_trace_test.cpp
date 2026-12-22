#include "capture_gap_trace.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

std::string read(const std::filesystem::path& path)
{
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int main(int argc, char** argv)
{
    if (argc == 2)
    {
        rkrobot::CaptureGapTrace trace;
        trace.arm(argv[1]);
        assert(trace.freeze(100, 102, 123456));
        std::cout << "PASS: synthetic trigger froze private trace instance\n";
        return 0;
    }
    assert(argc == 1);
    char name[] = "/tmp/rk3576-gap-test-XXXXXX";
    const auto directory = std::filesystem::path(mkdtemp(name));
    std::ofstream(directory / "trace_marker");
    std::ofstream(directory / "tracing_on") << '1';
    rkrobot::CaptureGapTrace trace;
    assert(!trace.freeze(1, 3, 123)); // Disabled never touches trace controls.
    trace.arm(directory);
    assert(trace.freeze(1, 3, 123));
    assert(read(directory / "tracing_on") == "0");
    assert(read(directory / "trace_marker") == "capture_gap previous=1 current=3 timestamp_us=123\n");
    assert(!trace.freeze(3, 5, 456));
    assert(read(directory / "trace_marker").find("456") == std::string::npos);
    bool failed = false;
    try { trace.arm((directory / "missing").string()); }
    catch (const std::runtime_error&) { failed = true; }
    assert(failed && !trace.freeze(5, 7, 789));
    trace.arm(directory);
    trace.reset();
    assert(!trace.freeze(7, 9, 999));
    std::filesystem::remove_all(directory);
    std::cout << "PASS: disabled, one-shot marker/freeze and failed-arm descriptor cleanup\n";
}
