#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rkrobot
{
struct Detection
{
    float x{}, y{}, width{}, height{}, score{}; // Normalized, unrotated source coordinates.
    int category{};
};

// Application scope: semantic person detections; other motion uses SceneMotion.
void retain_person_detections(std::vector<Detection>& boxes);

// YOLO26 one-to-one heads: scores [1,80,P], xyxy [1,4,P], P from input size.
// Coordinates are in the square letterboxed input. No NMS is used.
std::vector<Detection> decode_yolo26(const float* scores,
                                     std::size_t score_count,
                                     const float* boxes,
                                     std::size_t box_count,
                                     float source_aspect,
                                     float threshold = 0.4f,
                                     int input_size = 640);

struct QuantizedDetectionTensor
{
    const std::int8_t* data{};
    std::size_t elements{};
    float scale{};
    std::int32_t zero_point{};
};

std::vector<Detection> decode_yolo26_int8(const QuantizedDetectionTensor& scores,
                                          const QuantizedDetectionTensor& boxes,
                                          float source_aspect,
                                          float threshold = 0.4f,
                                          int input_size = 640);

int detection_point_count(int input_size);

// Small luma image in source coordinates, with the model's letterbox removed.
struct DetectionImage
{
    static constexpr int side = 128;
    std::uint64_t input_ns{};
    std::array<std::uint8_t, side * side> luma{};
};

bool locate_detection(const DetectionImage& reference,
                      const DetectionImage& target,
                      Detection& box);

// All timestamps use the common GStreamer clock in nanoseconds.
class DetectionTracker
{
  public:
    void update(const std::vector<Detection>& observations, std::uint64_t input_ns,
                std::uint64_t lifetime_ns = 120'000'000);
    using Locate = std::function<bool(Detection&, std::uint64_t)>;
    std::vector<Detection> boxes_at(std::uint64_t input_ns, const Locate& locate = {},
                                    std::uint64_t lifetime_ns = 120'000'000) const;
    void clear();

  private:
    struct Track
    {
        Detection box;
        std::uint64_t updated_ns{};
        float measured_x{}, measured_y{};
        float previous_dx{}, previous_dy{};
        float vx{}, vy{};
        bool confirmed{};
        bool moving{};
        unsigned quiet_updates{};
    };

    std::vector<Track> tracks_;
    std::uint64_t last_input_ns_{};
};

enum class DetectionCores
{
    Core0,
    Core1,
    Dual,
    Split
};

class ObjectDetector
{
  public:
    explicit ObjectDetector(const std::string& model,
                            DetectionCores cores = DetectionCores::Dual,
                            bool native_outputs = true);
    ~ObjectDetector();
    int input_size() const;
    ObjectDetector(const ObjectDetector&) = delete;
    ObjectDetector& operator=(const ObjectDetector&) = delete;
    void bind_rgb_input();
    unsigned char* bound_rgb_input() const;
    int bound_fd() const;
    void sync_bound(bool to_device);
    std::vector<Detection> infer(const unsigned char* rgb, std::size_t size, float aspect);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
