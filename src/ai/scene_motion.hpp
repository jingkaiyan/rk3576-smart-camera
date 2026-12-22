#pragma once
#include "object_detection.hpp"
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

namespace rkrobot
{
struct SceneMotion
{
    bool ready{};
    bool scene_change{};
    std::uint64_t input_ns{};
    float changed_fraction{};
    std::vector<Detection> regions; // Image changes, never semantic object classes.
};

// Fixed-camera image differences. Broad scene/lighting changes are not object motion.
class SceneMotionDetector
{
  public:
    SceneMotion update(const DetectionImage& image);

  private:
    DetectionImage reference_;
    SceneMotion latest_;
    std::uint64_t settle_until_ns_{};
};
// One replaceable pending image; inference never waits for motion analysis.
class SceneMotionWorker
{
  public:
    SceneMotionWorker();
    ~SceneMotionWorker();
    SceneMotion submit(const DetectionImage& image);

  private:
    void run();
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<DetectionImage> pending_;
    SceneMotion latest_;
    std::uint64_t submitted_ns_{};
    bool stopping_{};
    std::thread thread_;
};
} // namespace rkrobot
