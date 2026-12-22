#include "ts_timestamp_mutator.hpp"
#include <array>
#include <algorithm>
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

std::array<std::uint8_t, 188> packet()
{
    std::array<std::uint8_t, 188> data;
    data.fill(0xff);
    const std::uint8_t header[] = {0x47,
                                   0x41,
                                   0x00,
                                   0x10,
                                   0,
                                   0,
                                   1,
                                   0xe0,
                                   0,
                                   0,
                                   0x80,
                                   0x80,
                                   5,
                                   0x21,
                                   0x00,
                                   0x05,
                                   0xbf,
                                   0x21}; // PTS=90000, one second.
    std::copy(std::begin(header), std::end(header), data.begin());
    return data;
}
} // namespace

int main()
{
    try
    {
        auto data = packet();
        const auto original = data;
        rkrobot::TsTimestampMutator mutation(3000, 1);
        require(mutation.process(data.data(), data.size()), "valid packet rejected");
        const auto state = mutation.snapshot();
        require(state.injected && state.before_pts == 90000 && state.after_pts == 360000,
                "known 90 kHz PTS vector shifted incorrectly");
        const std::uint8_t expected[] = {0x21, 0x00, 0x15, 0xfc, 0x81};
        require(std::equal(std::begin(expected), std::end(expected), data.begin() + 13),
                "PES timestamp bytes do not match the independent known vector");
        for (std::size_t index = 0; index < data.size(); ++index)
        {
            require((index >= 13 && index < 18) || data[index] == original[index],
                    "mutation altered bytes outside the PTS field");
        }
        auto second = original;
        mutation.process(second.data(), second.size());
        require(second == original, "fault was injected more than once");
        auto with_dts = original;
        with_dts[11] = 0xc0;
        with_dts[12] = 10;
        with_dts[13] = 0x31;
        const std::uint8_t dts[] = {0x11, 0x00, 0x05, 0xbf, 0x21};
        std::copy(std::begin(dts), std::end(dts), with_dts.begin() + 18);
        rkrobot::TsTimestampMutator both(1, 1);
        both.process(with_dts.data(), with_dts.size());
        require(both.snapshot().injected && with_dts[13] == 0x31 && with_dts[18] == 0x11
                    && with_dts[17] == 0xd5 && with_dts[22] == 0xd5,
                "PTS/DTS prefixes or matching clock shift were corrupted");
        auto wrap = original;
        const std::uint8_t maximum[] = {0x2f, 0xff, 0xff, 0xff, 0xff};
        std::copy(std::begin(maximum), std::end(maximum), wrap.begin() + 13);
        rkrobot::TsTimestampMutator wrapped(1, 1);
        wrapped.process(wrap.data(), wrap.size());
        require(wrapped.snapshot().after_pts == 89, "33-bit PTS wrap was not retained");
        auto negative = original;
        rkrobot::TsTimestampMutator backwards(-2000, 1);
        backwards.process(negative.data(), negative.size());
        require(backwards.snapshot().after_pts == ((std::uint64_t{1} << 33) - 90000),
                "negative timestamp shifts did not wrap in the 33-bit domain");
        auto other = original;
        other[2] = 1;
        rkrobot::TsTimestampMutator pid_guard(3000, 1);
        require(pid_guard.process(other.data(), other.size()) && !pid_guard.snapshot().injected,
                "non-target PID was mutated");
        auto malformed = original;
        malformed[15] &= 0xfe;
        rkrobot::TsTimestampMutator header_guard(3000, 1);
        require(header_guard.process(malformed.data(), malformed.size())
                    && !header_guard.snapshot().injected,
                "invalid marker bits accepted");
        require(!header_guard.process(malformed.data(), 187), "partial TS packet accepted");
        std::cout << "Controlled TS timestamp mutation contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
