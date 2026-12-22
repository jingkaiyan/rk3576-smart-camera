#pragma once
#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace rkrobot
{
using PosePoint = std::array<double, 3>;
using PosePixel = std::array<double, 2>;

enum class PoseImageGeometry
{
    Unverified,
    Brown5,
    Rectified
};

struct PoseCamera
{
    std::string calibration_id;
    unsigned width{}, height{};
    double fx{}, fy{}, cx{}, cy{};
    std::array<double, 5> distortion{}; // k1, k2, p1, p2, k3.
    PoseImageGeometry geometry{PoseImageGeometry::Unverified};
};

struct PoseObject
{
    std::string object_id;
    std::string geometry_version;
    // Ordered, unique, non-coplanar object points in metres. First baseline: 6..64.
    std::vector<PosePoint> keypoints_m;
};

struct ObjectToCamera
{
    // Row-major SO(3); Pc = R * Po + t. Camera axes: right, down, forward.
    std::array<double, 9> rotation{1, 0, 0, 0, 1, 0, 0, 0, 1};
    PosePoint translation_m{};
};

struct PoseKeypoint
{
    std::size_t index{};
    PosePixel pixel{}; // Original calibrated image coordinates, not network/Qt coordinates.
    double confidence{};
    bool visible{false};
};

struct PoseSolverOptions
{
    double min_confidence{0.5};
    unsigned min_inliers{6};
    unsigned iterations{100};
    double ransac_threshold_px{3.0};
    double max_inlier_rms_px{2.0};
    double min_depth_m{0.01};
    double max_depth_m{10.0};
};

enum class PoseStatus
{
    Valid,
    InvalidCamera,
    InvalidObject,
    InvalidOptions,
    InvalidObservation,
    TooFewPoints,
    DegenerateGeometry,
    SolverFailed,
    DepthRejected,
    ReprojectionRejected
};

struct PoseSolution
{
    PoseStatus status{PoseStatus::SolverFailed};
    std::optional<ObjectToCamera> pose;
    unsigned candidate_count{};
    std::vector<std::size_t> inlier_indices; // Original object keypoint IDs.
    double inlier_rms_px{};
};

// No camera access, network, global RNG changes, or model dependency.
// OpenCV exceptions become an explicit invalid result, never a zero-valued valid pose.
PoseSolution solve_pose(const PoseCamera& camera,
                        const PoseObject& object,
                        const std::vector<PoseKeypoint>& keypoints,
                        const PoseSolverOptions& options = {});
std::optional<std::vector<PosePixel>> project_pose(const PoseCamera& camera,
                                                   const ObjectToCamera& pose,
                                                   const std::vector<PosePoint>& points);
const char* pose_status_name(PoseStatus status);
} // namespace rkrobot
