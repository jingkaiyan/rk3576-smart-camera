#include <chrono>
#include <cstdint>
#include <cstdio>

// No frame pointers: resolving this chain exercises DWARF unwinding.
__attribute__((noinline)) std::uint64_t mix_samples(std::uint64_t value)
{
    for (int i = 0; i < 20000; ++i) {
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
    }
    return value;
}

__attribute__((noinline)) std::uint64_t process_frame(std::uint64_t value)
{
    return mix_samples(value) + 1;
}

__attribute__((noinline)) std::uint64_t run_pipeline(std::uint64_t value)
{
    return process_frame(value) + 1;
}

int main()
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::uint64_t value = 1;
    while (std::chrono::steady_clock::now() < deadline) {
        value = run_pipeline(value);
    }
    std::printf("%llu\n", static_cast<unsigned long long>(value));
}
