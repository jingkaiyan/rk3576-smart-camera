#pragma once
#include <cstdint>
namespace rkrobot {
// Select by capture PTS of the displayed frame. Never extrapolate past 50 ms.
inline int overlay_step60(std::uint64_t input, std::uint64_t displayed) {
    if (!input || !displayed) return 0;
    if (displayed < input) return input-displayed > 60000000 ? -1 : 0;
    auto dt=displayed-input;
    if (dt>120000000) return -1;
    if (dt>=50000000) return 3;
    return int((dt*60+500000000)/1000000000);
}
}
