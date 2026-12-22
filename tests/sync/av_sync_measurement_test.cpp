#include "av_sync_measurement.hpp"
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        rkrobot::AvSyncMeasurement measure;
        auto result = measure.result(0, 40);
        require(!result.passed && !result.maximum_error_ms,
                "No signal must not produce a zero-error synchronization result");
        for (const auto second : {1, 3, 5})
        {
            measure.video_frame(true, second * 1000000000LL);
            measure.video_frame(false, second * 1000000000LL + 100000000);
        }
        result = measure.result(0, 40);
        require(result.video_markers_ms.size() == 3 && result.audio_markers_ms.empty()
                    && !result.passed && !result.maximum_error_ms,
                "Missing audio landmarks must be rejected without fabricating an error");
        measure.video_frame(false, -1);
        measure.video_frame(false, 0);
        result = measure.result(0, 40);
        require(result.invalid_timestamps == 1 && result.timestamp_regressions == 1,
                "Invalid and backward media timestamps must remain visible");
        require(measure.begin_audio_buffer(1000000000), "valid audio buffer rejected");
        // Inferred sample positions may overlap during transport clock recovery;
        // only the actual buffer PTS contributes to the timestamp regression count.
        measure.audio_sample(0, 1001000000);
        require(measure.begin_audio_buffer(1000500000), "forward audio buffer rejected");
        measure.audio_sample(0, 1000500000);
        require(measure.result(0, 40).timestamp_regressions == 1,
                "inferred sample overlap was mistaken for a buffer PTS regression");
        measure.begin_audio_buffer(0);
        require(!measure.begin_audio_buffer(-1), "invalid audio timestamp accepted");
        result = measure.result(0, 40);
        require(result.invalid_timestamps == 2 && result.timestamp_regressions == 2,
                "actual audio buffer timestamp errors were not counted");
        std::cout << "A/V content measurement negative contracts passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
