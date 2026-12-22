#include "pose3d.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace
{
using namespace rkrobot;

void require(bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

PoseObject object()
{
    PoseObject result{"synthetic_box", "fixture-v1", {}};
    for (const double x : {-0.1, 0.1})
    {
        for (const double y : {-0.06, 0.06})
        {
            for (const double z : {-0.04, 0.04})
            {
                result.keypoints_m.push_back({x, y, z});
            }
        }
    }
    result.keypoints_m.insert(result.keypoints_m.end(),
                              {{0.1, 0, 0}, {-0.1, 0, 0}, {0, 0.06, 0}, {0, -0.06, 0}});
    return result;
}

PoseCamera camera()
{
    return {"synthetic-camera", 1280, 720, 900, 880, 640, 360, {}, PoseImageGeometry::Rectified};
}

ObjectToCamera truth()
{
    const auto c = std::cos(0.35), s = std::sin(0.35);
    return {{c, 0, s, 0, 1, 0, -s, 0, c}, {0.03, -0.02, 0.8}};
}

// Independent Brown projection formula; does not call project_pose/OpenCV.
std::vector<PoseKeypoint> observations(const PoseCamera& c, const PoseObject& o)
{
    const auto pose = truth();
    std::vector<PoseKeypoint> result;
    for (std::size_t i = 0; i < o.keypoints_m.size(); ++i)
    {
        const auto& p = o.keypoints_m[i];
        PosePoint q = pose.translation_m;
        for (unsigned row = 0; row < 3; ++row)
        {
            for (unsigned col = 0; col < 3; ++col)
            {
                q[row] += pose.rotation[row * 3 + col] * p[col];
            }
        }
        const double x = q[0] / q[2], y = q[1] / q[2], r2 = x * x + y * y;
        const auto& d = c.distortion;
        const double radial = 1 + d[0] * r2 + d[1] * r2 * r2 + d[4] * r2 * r2 * r2;
        const double xd = x * radial + 2 * d[2] * x * y + d[3] * (r2 + 2 * x * x);
        const double yd = y * radial + d[2] * (r2 + 2 * y * y) + 2 * d[3] * x * y;
        result.push_back({i, {c.fx * xd + c.cx, c.fy * yd + c.cy}, 1, true});
    }
    return result;
}

void accurate(const PoseSolution& solution, double tolerance)
{
    require(solution.status == PoseStatus::Valid && solution.pose.has_value(),
            "valid pose required");
    const auto expected = truth();
    for (unsigned i = 0; i < 3; ++i)
    {
        require(std::abs(solution.pose->translation_m[i] - expected.translation_m[i]) < tolerance,
                "translation recovery");
    }
    for (unsigned i = 0; i < 9; ++i)
    {
        require(std::abs(solution.pose->rotation[i] - expected.rotation[i]) < tolerance,
                "rotation recovery");
    }
}

void rejected(const PoseSolution& result, PoseStatus expected)
{
    require(result.status == expected && !result.pose,
            "invalid result must not expose a valid pose");
}
} // namespace

int main()
{
    const auto c = camera();
    const auto o = object();
    auto points = observations(c, o);
    accurate(solve_pose(c, o, points), 1e-5);
    const auto projected = project_pose(c, truth(), o.keypoints_m);
    require(projected.has_value(), "project calibrated points");
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        for (unsigned axis = 0; axis < 2; ++axis)
        {
            require(std::abs((*projected)[i][axis] - points[i].pixel[axis]) < 1e-8,
                    "projection agrees with independent formula");
        }
    }

    auto raw = c;
    raw.geometry = PoseImageGeometry::Brown5;
    raw.distortion = {-0.15, 0.03, 0.001, -0.002, 0.01};
    accurate(solve_pose(raw, o, observations(raw, o)), 1e-5);
    raw.geometry = PoseImageGeometry::Rectified;
    rejected(solve_pose(raw, o, points), PoseStatus::InvalidCamera);
    raw = c;
    raw.geometry = PoseImageGeometry::Unverified;
    rejected(solve_pose(raw, o, points), PoseStatus::InvalidCamera);

    points[0].pixel[0] += 60;
    points[1].visible = false;
    points[2].confidence = 0.1;
    const auto robust = solve_pose(c, o, points);
    accurate(robust, 1e-4);
    require(robust.candidate_count == 10 && robust.inlier_indices.size() == 9,
            "visibility/confidence filtering and RANSAC outlier rejection");
    for (const auto id : robust.inlier_indices)
    {
        require(id != 0 && id != 1 && id != 2, "inliers preserve original keypoint IDs");
    }

    points = observations(c, o);
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        points[i].pixel[0] += i % 2 ? 0.2 : -0.2;
        points[i].pixel[1] += i % 3 ? 0.1 : -0.1;
    }
    accurate(solve_pose(c, o, points), 0.01);
    PoseSolverOptions strict;
    strict.max_inlier_rms_px = 1e-6;
    rejected(solve_pose(c, o, points, strict), PoseStatus::ReprojectionRejected);

    points = observations(c, o);
    points.resize(5);
    rejected(solve_pose(c, o, points), PoseStatus::TooFewPoints);
    points = observations(c, o);
    points[1].index = points[0].index;
    rejected(solve_pose(c, o, points), PoseStatus::InvalidObservation);
    points[1].index = 64;
    rejected(solve_pose(c, o, points), PoseStatus::InvalidObservation);
    points = observations(c, o);
    points[0].pixel[0] = std::numeric_limits<double>::quiet_NaN();
    rejected(solve_pose(c, o, points), PoseStatus::InvalidObservation);
    points = observations(c, o);
    points[0].pixel[0] = c.width;
    rejected(solve_pose(c, o, points), PoseStatus::InvalidObservation);
    points = observations(c, o);
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        points[i].pixel = {100.0 + i, 100};
    }
    rejected(solve_pose(c, o, points), PoseStatus::DegenerateGeometry);
    auto planar = o;
    for (auto& p : planar.keypoints_m)
    {
        p[2] = 0.01 * p[0] + 0.02 * p[1];
    }
    // Avoid duplicate points after flattening so this specifically exercises rank rejection.
    planar.keypoints_m.resize(6);
    for (std::size_t i = 0; i < planar.keypoints_m.size(); ++i)
    {
        planar.keypoints_m[i] = {0.01 * i, 0.005 * (i * i), 0};
    }
    rejected(solve_pose(c, planar, observations(c, planar)), PoseStatus::DegenerateGeometry);
    auto invalid = o;
    invalid.keypoints_m[1] = invalid.keypoints_m[0];
    rejected(solve_pose(c, invalid, observations(c, o)), PoseStatus::InvalidObject);
    PoseSolverOptions options;
    options.max_depth_m = 0.5;
    rejected(solve_pose(c, o, observations(c, o), options), PoseStatus::DepthRejected);
    options.min_confidence = std::numeric_limits<double>::infinity();
    rejected(solve_pose(c, o, observations(c, o), options), PoseStatus::InvalidOptions);
    auto bad_pose = truth();
    bad_pose.rotation[0] = 2;
    require(!project_pose(c, bad_pose, o.keypoints_m), "reject non-SO3 projection");
    bad_pose = truth();
    bad_pose.translation_m[2] = -1;
    require(!project_pose(c, bad_pose, o.keypoints_m), "reject points behind camera");
    require(!project_pose(c, truth(), {}), "reject empty projection");
    std::cout << "Synthetic pose contracts passed; not a real-camera accuracy measurement\n";
}
