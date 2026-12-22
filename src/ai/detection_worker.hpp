#pragma once
#include "object_detection.hpp"
#include "scene_motion.hpp"
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace rkrobot
{
class SharedVideoSource;

struct DetectionSnapshot
{
    int input_size{640};
    bool active{}, ready{}, selfpath{}, rga{}, range_normalized{}, usable{};
    std::uint64_t frames{}, expired_inputs{}, stale_results{}, peak_boxes{}, rga_calls{};
    std::uint64_t input_ns{}, visual_matches{}, visual_motion_matches{};
    double inference_ms{}, frame_age_ms{}, result_age_ms{};
    double preprocess_ms{}, inference_total_ms{}, preprocess_total_ms{}, elapsed_ms{};
    std::string error;
    std::vector<Detection> boxes;
    SceneMotion motion;
};

// A fresh empty result means no detected object; an unavailable result means unknown.
inline bool detection_result_usable(const DetectionSnapshot& result, unsigned rate, double age_ms)
{
    return result.active && result.ready && result.error.empty() && rate > 0
           && result.frames > 0 && result.input_ns > 0
           && std::isfinite(result.frame_age_ms) && result.frame_age_ms >= 0
           && std::isfinite(age_ms) && age_ms >= 0
           && result.frame_age_ms + age_ms <= 250;
}

// One pull thread owns RKNN; the GUI only reads mutex-protected snapshots.
class DetectionWorker
{
  public:
    DetectionWorker();
    ~DetectionWorker();
    DetectionWorker(const DetectionWorker&) = delete;
    DetectionWorker& operator=(const DetectionWorker&) = delete;
    void start(const std::shared_ptr<SharedVideoSource>& source,
               const std::string& model,
               DetectionCores cores = DetectionCores::Dual,
               bool use_rga = true,
               std::optional<unsigned> initial_rate = std::nullopt,
               bool dma_selfpath = false);
    void stop();
    void set_rate_limit(unsigned fps);
    unsigned rate_limit() const;
    void wait_for_result(std::uint64_t previous) const;
    DetectionSnapshot snapshot() const;
    std::vector<Detection> display_boxes(std::uint64_t displayed_input_ns) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
