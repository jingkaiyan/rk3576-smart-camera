#include "realtime_speech_filter.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}

std::vector<std::int16_t> signal(std::size_t count)
{
    std::vector<std::int16_t> result(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        result[i] =
            static_cast<std::int16_t>(8000 * std::sin(i * 0.09) + 1000 * std::sin(i * 0.007));
    }
    return result;
}

std::vector<std::int16_t> reference(const std::vector<std::int16_t>& input, rkrobot::SpeechInputProfile profile)
{
    const int suppression = profile == rkrobot::SpeechInputProfile::k7_live ? -18 :
        profile == rkrobot::SpeechInputProfile::k7_analog ? -24 : -12;
    rkrobot::SpeechDenoiser denoiser(1, suppression, profile);
    std::vector<std::int16_t> result;
    std::array<std::int16_t, 480> frame{};
    const auto frames = (input.size() + 479) / 480;
    for (std::size_t block = 0; block <= frames; ++block)
    {
        frame.fill(0);
        const auto begin = std::min(input.size(), block * 480);
        const auto count = std::min<std::size_t>(480, input.size() - begin);
        if (count)
        {
            std::copy_n(input.data() + begin, count, frame.data());
        }
        denoiser.process(frame.data(), frame.size());
        if (block)
        {
            const auto kept = std::min<std::size_t>(480, input.size() - result.size());
            result.insert(result.end(), frame.begin(), frame.begin() + kept);
        }
    }
    return result;
}

void checks_chunking_and_tail(std::size_t count, rkrobot::SpeechInputProfile profile)
{
    const auto input = signal(count);
    rkrobot::RealtimeSpeechFilter filter(profile);
    std::vector<std::int16_t> actual;
    const auto emit = [&](const std::int16_t* samples, std::size_t size, std::uint64_t offset)
    {
        require(offset == actual.size(), "output offset has gaps");
        actual.insert(actual.end(), samples, samples + size);
        return true;
    };
    std::size_t cursor = 0;
    for (std::size_t chunk = 1; cursor < input.size(); chunk = chunk % 997 + 37)
    {
        const auto size = std::min(chunk, input.size() - cursor);
        require(filter.push(input.data() + cursor, size, emit), "push failed");
        cursor += size;
    }
    require(filter.finish(emit), "tail drain failed");
    require(filter.finish(emit), "duplicate EOS failed");
    require(actual == reference(input, profile), "stream differs from padded offline reference");
    require(filter.input_samples() == count && filter.output_samples() == count,
            "sample count changed");
    filter.reset();
    actual.clear();
    require(filter.push(input.data(), input.size(), emit) && filter.finish(emit), "reset failed");
    require(actual == reference(input, profile), "previous stream state leaked");
}

void checks_failure_and_delay()
{
    rkrobot::RealtimeSpeechFilter filter;
    auto input = signal(960);
    require(!filter.push(input.data(),
                         input.size(),
                         [](const auto*, auto, auto)
                         {
                             return false;
                         }),
            "downstream failure ignored");
    filter.reset();
    std::vector<std::int16_t> impulse(48000);
    impulse[12000] = 28000;
    std::vector<std::int16_t> output;
    const auto emit = [&](const std::int16_t* data, std::size_t count, std::uint64_t)
    {
        output.insert(output.end(), data, data + count);
        return true;
    };
    require(filter.push(impulse.data(), impulse.size(), emit) && filter.finish(emit),
            "impulse failed");
    const auto peak =
        std::max_element(output.begin(),
                         output.end(),
                         [](auto a, auto b)
                         {
                             return std::abs(static_cast<int>(a)) < std::abs(static_cast<int>(b));
                         });
    require(static_cast<std::size_t>(peak - output.begin()) == 12000,
            "runtime algorithm delay differs from compensated 480 samples");
}
} // namespace

int main()
{
    try
    {
        for (std::size_t size : {0u, 1u, 479u, 480u, 481u, 960u, 1003u, 2503u})
        {
            checks_chunking_and_tail(size, rkrobot::SpeechInputProfile::standard);
            checks_chunking_and_tail(size, rkrobot::SpeechInputProfile::k7_analog);
            checks_chunking_and_tail(size, rkrobot::SpeechInputProfile::k7_live);
        }
        checks_failure_and_delay();
        std::cout << "realtime speech filter contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
