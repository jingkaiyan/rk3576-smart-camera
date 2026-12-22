#include "pose3d.hpp"
#include <opencv2/calib3d.hpp>
#include <algorithm>
#include <cmath>

namespace rkrobot
{
namespace
{
constexpr double rank_tolerance = 1e-4;

template <typename Values> bool finite(const Values& values)
{
    return std::all_of(values.begin(),
                       values.end(),
                       [](double v)
                       {
                           return std::isfinite(v);
                       });
}

bool camera_valid(const PoseCamera& c)
{
    if (c.calibration_id.empty() || c.calibration_id.size() > 128 || !c.width || !c.height
        || c.width > 32768 || c.height > 32768 || !std::isfinite(c.fx) || !std::isfinite(c.fy)
        || !std::isfinite(c.cx) || !std::isfinite(c.cy) || c.fx <= 0 || c.fy <= 0
        || !finite(c.distortion))
    {
        return false;
    }
    if (c.geometry == PoseImageGeometry::Brown5)
    {
        return true;
    }
    return c.geometry == PoseImageGeometry::Rectified
           && std::all_of(c.distortion.begin(),
                          c.distortion.end(),
                          [](double v)
                          {
                              return v == 0;
                          });
}

cv::Matx33d intrinsics(const PoseCamera& c)
{
    return {c.fx, 0, c.cx, 0, c.fy, c.cy, 0, 0, 1};
}

bool rank_sufficient(const cv::Mat& coordinates, int rank)
{
    cv::Mat mean, centered;
    cv::reduce(coordinates, mean, 0, cv::REDUCE_AVG);
    centered = coordinates - cv::repeat(mean, coordinates.rows, 1);
    cv::SVD svd(centered, cv::SVD::NO_UV);
    return svd.w.rows >= rank && svd.w.at<double>(0) > 1e-9
           && svd.w.at<double>(rank - 1) / svd.w.at<double>(0) >= rank_tolerance;
}

bool object_valid(const PoseObject& object)
{
    if (object.object_id.empty() || object.object_id.size() > 128 || object.geometry_version.empty()
        || object.geometry_version.size() > 128 || object.keypoints_m.size() < 6
        || object.keypoints_m.size() > 64)
    {
        return false;
    }
    for (std::size_t i = 0; i < object.keypoints_m.size(); ++i)
    {
        if (!finite(object.keypoints_m[i]))
        {
            return false;
        }
        for (std::size_t j = 0; j < i; ++j)
        {
            if (object.keypoints_m[i] == object.keypoints_m[j])
            {
                return false;
            }
        }
    }
    return true;
}

std::vector<cv::Point3d> points3(const std::vector<PosePoint>& input)
{
    std::vector<cv::Point3d> output;
    output.reserve(input.size());
    for (const auto& p : input)
    {
        output.emplace_back(p[0], p[1], p[2]);
    }
    return output;
}

bool geometry_valid(const std::vector<cv::Point3d>& object, const std::vector<cv::Point2d>& image)
{
    return rank_sufficient(cv::Mat(object).reshape(1), 3)
           && rank_sufficient(cv::Mat(image).reshape(1), 2);
}

bool options_valid(const PoseSolverOptions& o)
{
    return std::isfinite(o.min_confidence) && o.min_confidence >= 0 && o.min_confidence <= 1
           && o.min_inliers >= 6 && o.min_inliers <= 64 && o.iterations > 0 && o.iterations <= 10000
           && std::isfinite(o.ransac_threshold_px) && o.ransac_threshold_px > 0
           && o.ransac_threshold_px <= 100 && std::isfinite(o.max_inlier_rms_px)
           && o.max_inlier_rms_px > 0 && o.max_inlier_rms_px <= 100 && std::isfinite(o.min_depth_m)
           && std::isfinite(o.max_depth_m) && o.min_depth_m > 0 && o.max_depth_m > o.min_depth_m;
}

bool depth_valid(const ObjectToCamera& pose,
                 const std::vector<PosePoint>& points,
                 double min,
                 double max)
{
    for (const auto& point : points)
    {
        const auto z = pose.rotation[6] * point[0] + pose.rotation[7] * point[1]
                       + pose.rotation[8] * point[2] + pose.translation_m[2];
        if (!std::isfinite(z) || z < min || z > max)
        {
            return false;
        }
    }
    return true;
}

struct Correspondences
{
    std::vector<cv::Point3d> object_points;
    std::vector<cv::Point2d> pixels;
    std::vector<std::size_t> ids;
};

PoseStatus select_points(const PoseCamera& camera,
                         const PoseObject& object,
                         const std::vector<PoseKeypoint>& observations,
                         const PoseSolverOptions& options,
                         Correspondences& selected)
{
    if (observations.size() > 64)
    {
        return PoseStatus::InvalidObservation;
    }

    std::array<bool, 64> seen{};
    for (const auto& k : observations)
    {
        if (k.index >= object.keypoints_m.size() || seen[k.index] || !finite(k.pixel)
            || !std::isfinite(k.confidence) || k.confidence < 0 || k.confidence > 1)
        {
            return PoseStatus::InvalidObservation;
        }
        seen[k.index] = true;
        if (!k.visible || k.confidence < options.min_confidence)
        {
            continue;
        }
        if (k.pixel[0] < 0 || k.pixel[1] < 0 || k.pixel[0] >= camera.width
            || k.pixel[1] >= camera.height)
        {
            return PoseStatus::InvalidObservation;
        }
        const auto& p = object.keypoints_m[k.index];
        selected.object_points.emplace_back(p[0], p[1], p[2]);
        selected.pixels.emplace_back(k.pixel[0], k.pixel[1]);
        selected.ids.push_back(k.index);
    }
    if (selected.ids.size() < options.min_inliers)
    {
        return PoseStatus::TooFewPoints;
    }
    if (!geometry_valid(selected.object_points, selected.pixels))
    {
        return PoseStatus::DegenerateGeometry;
    }

    return PoseStatus::Valid;
}

PoseStatus estimate_pose(const PoseCamera& camera,
                         const PoseSolverOptions& options,
                         const Correspondences& selected,
                         Correspondences& inlier,
                         cv::Mat& rotation_vector,
                         cv::Mat& translation)
{
    cv::Mat inliers;
    if (!cv::solvePnPRansac(selected.object_points,
                            selected.pixels,
                            intrinsics(camera),
                            camera.distortion,
                            rotation_vector,
                            translation,
                            false,
                            options.iterations,
                            static_cast<float>(options.ransac_threshold_px),
                            0.99,
                            inliers,
                            cv::SOLVEPNP_EPNP)
        || inliers.total() < options.min_inliers)
    {
        return PoseStatus::SolverFailed;
    }

    for (std::size_t i = 0; i < inliers.total(); ++i)
    {
        const auto index = static_cast<std::size_t>(inliers.at<int>(static_cast<int>(i)));
        if (index >= selected.ids.size())
        {
            return PoseStatus::SolverFailed;
        }
        inlier.object_points.push_back(selected.object_points[index]);
        inlier.pixels.push_back(selected.pixels[index]);
        inlier.ids.push_back(selected.ids[index]);
    }
    if (!geometry_valid(inlier.object_points, inlier.pixels))
    {
        return PoseStatus::DegenerateGeometry;
    }
    if (!cv::solvePnP(inlier.object_points,
                      inlier.pixels,
                      intrinsics(camera),
                      camera.distortion,
                      rotation_vector,
                      translation,
                      true,
                      cv::SOLVEPNP_ITERATIVE))
    {
        return PoseStatus::SolverFailed;
    }

    return PoseStatus::Valid;
}

PoseSolution solve(const PoseCamera& camera,
                   const PoseObject& object,
                   const std::vector<PoseKeypoint>& observations,
                   const PoseSolverOptions& options)
{
    PoseSolution result;
    const auto fail = [&](PoseStatus status)
    {
        result.status = status;
        return result;
    };
    if (!camera_valid(camera))
    {
        return fail(PoseStatus::InvalidCamera);
    }
    if (!object_valid(object))
    {
        return fail(PoseStatus::InvalidObject);
    }
    if (!options_valid(options))
    {
        return fail(PoseStatus::InvalidOptions);
    }
    Correspondences selected, inlier;
    const auto selection = select_points(camera, object, observations, options, selected);
    result.candidate_count = selected.ids.size();
    if (selection != PoseStatus::Valid)
    {
        return fail(selection);
    }
    cv::Mat rotation_vector, translation;
    const auto estimation =
        estimate_pose(camera, options, selected, inlier, rotation_vector, translation);
    result.inlier_indices = inlier.ids;
    if (estimation != PoseStatus::Valid)
    {
        return fail(estimation);
    }

    cv::Mat rotation;
    cv::Rodrigues(rotation_vector, rotation);
    ObjectToCamera pose;
    for (unsigned row = 0; row < 3; ++row)
    {
        pose.translation_m[row] = translation.at<double>(row);
        for (unsigned col = 0; col < 3; ++col)
        {
            pose.rotation[row * 3 + col] = rotation.at<double>(row, col);
        }
    }
    if (!finite(pose.rotation) || !finite(pose.translation_m))
    {
        return fail(PoseStatus::SolverFailed);
    }
    if (!depth_valid(pose, object.keypoints_m, options.min_depth_m, options.max_depth_m))
    {
        return fail(PoseStatus::DepthRejected);
    }

    std::vector<cv::Point2d> projected;
    cv::projectPoints(inlier.object_points,
                      rotation_vector,
                      translation,
                      intrinsics(camera),
                      camera.distortion,
                      projected);
    double squared = 0;
    for (std::size_t i = 0; i < projected.size(); ++i)
    {
        const auto delta = projected[i] - inlier.pixels[i];
        squared += delta.dot(delta);
    }
    result.inlier_rms_px = std::sqrt(squared / projected.size());
    if (!std::isfinite(result.inlier_rms_px) || result.inlier_rms_px > options.max_inlier_rms_px)
    {
        return fail(PoseStatus::ReprojectionRejected);
    }
    result.pose = pose;
    result.status = PoseStatus::Valid;
    return result;
}
} // namespace

PoseSolution solve_pose(const PoseCamera& camera,
                        const PoseObject& object,
                        const std::vector<PoseKeypoint>& keypoints,
                        const PoseSolverOptions& options)
{
    try
    {
        return solve(camera, object, keypoints, options);
    }
    catch (const cv::Exception&)
    {
        return {};
    }
}

std::optional<std::vector<PosePixel>> project_pose(const PoseCamera& camera,
                                                   const ObjectToCamera& pose,
                                                   const std::vector<PosePoint>& points)
{
    if (!camera_valid(camera) || points.empty() || points.size() > 64 || !finite(pose.rotation)
        || !finite(pose.translation_m))
    {
        return std::nullopt;
    }
    for (const auto& point : points)
    {
        if (!finite(point))
        {
            return std::nullopt;
        }
    }
    try
    {
        cv::Matx33d rotation(pose.rotation.data());
        const auto identity = rotation.t() * rotation;
        if (cv::norm(cv::Mat(identity), cv::Mat(cv::Matx33d::eye()), cv::NORM_INF) > 1e-6
            || std::abs(cv::determinant(rotation) - 1) > 1e-6
            || !depth_valid(pose, points, 1e-9, 1e9))
        {
            return std::nullopt;
        }
        cv::Mat rvec;
        cv::Rodrigues(rotation, rvec);
        std::vector<cv::Point2d> output;
        cv::projectPoints(points3(points),
                          rvec,
                          pose.translation_m,
                          intrinsics(camera),
                          camera.distortion,
                          output);
        std::vector<PosePixel> result;
        for (const auto& point : output)
        {
            if (!std::isfinite(point.x) || !std::isfinite(point.y))
            {
                return std::nullopt;
            }
            result.push_back({point.x, point.y});
        }
        return result;
    }
    catch (const cv::Exception&)
    {
        return std::nullopt;
    }
}

const char* pose_status_name(PoseStatus status)
{
    switch (status)
    {
    case PoseStatus::Valid:
        return "Valid";
    case PoseStatus::InvalidCamera:
        return "InvalidCamera";
    case PoseStatus::InvalidObject:
        return "InvalidObject";
    case PoseStatus::InvalidOptions:
        return "InvalidOptions";
    case PoseStatus::InvalidObservation:
        return "InvalidObservation";
    case PoseStatus::TooFewPoints:
        return "TooFewPoints";
    case PoseStatus::DegenerateGeometry:
        return "DegenerateGeometry";
    case PoseStatus::SolverFailed:
        return "SolverFailed";
    case PoseStatus::DepthRejected:
        return "DepthRejected";
    case PoseStatus::ReprojectionRejected:
        return "ReprojectionRejected";
    }
    return "Unknown";
}
} // namespace rkrobot
