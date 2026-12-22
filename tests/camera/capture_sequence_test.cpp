#include "capture_sequence.hpp"
#include <iostream>
#include <stdexcept>

int main()
{
    using namespace rkrobot;
    const auto check = [](std::uint32_t before, std::uint32_t after,
                          SequenceKind kind, std::uint32_t missing) {
        const auto step = compare_capture_sequence(before, after);
        if (step.kind != kind || step.missing != missing)
            throw std::runtime_error("Incorrect capture sequence classification");
    };
    check(0, 1, SequenceKind::Consecutive, 0);
    check(20, 24, SequenceKind::Gap, 3);
    check(24, 24, SequenceKind::Duplicate, 0);
    check(24, 23, SequenceKind::Backward, 0);
    check(70000, 0, SequenceKind::Backward, 0);
    check(0xffffffffu, 0, SequenceKind::Consecutive, 0);
    check(0xfffffffeu, 1, SequenceKind::Gap, 2);
    check(0, 0x80000000u, SequenceKind::Backward, 0);
    std::cout << "PASS: forward gaps, duplicates, resets and 32-bit wrap\n";
}
