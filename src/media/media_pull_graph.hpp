#pragma once
#include <string>

namespace rkrobot
{
struct StreamOptions;
enum class StreamProtocol;
enum class SrtTiming
{
    RecoverFromPcr,
    PreservePts
};
// Shared transport/parser/decoder contract for headless and Qt/Web pull consumers.
std::string build_pull_graph(const StreamOptions& options,
                             StreamProtocol protocol,
                             bool shared_output = false,
                             SrtTiming timing = SrtTiming::RecoverFromPcr);
} // namespace rkrobot
