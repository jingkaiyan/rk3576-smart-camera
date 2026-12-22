#include "pose3d.hpp"
#include <cmath>
#include <iomanip>
#include <iostream>
#include <string>

int main(int argc, char** argv)
{
    if (argc != 2 || std::string(argv[1]) != "--synthetic")
    {
        std::cerr << "usage: pose3d_probe --synthetic (no camera/model access)\n";
        return 2;
    }
    using namespace rkrobot;
    const PoseCamera camera{
        "synthetic-camera", 1280, 720, 900, 880, 640, 360, {}, PoseImageGeometry::Rectified};
    PoseObject object{"synthetic-box-not-real-calibration", "fixture-v1", {}};
    for (const double x : {-0.1, 0.1})
    {
        for (const double y : {-0.06, 0.06})
        {
            for (const double z : {-0.04, 0.04})
            {
                object.keypoints_m.push_back({x, y, z});
            }
        }
    }
    const double c = std::cos(0.35), s = std::sin(0.35);
    const ObjectToCamera truth{{c, 0, s, 0, 1, 0, -s, 0, c}, {0.03, -0.02, 0.8}};
    const auto pixels = project_pose(camera, truth, object.keypoints_m);
    if (!pixels)
    {
        return 1;
    }
    std::vector<PoseKeypoint> keypoints;
    for (std::size_t i = 0; i < pixels->size(); ++i)
    {
        keypoints.push_back({i, (*pixels)[i], 1, true});
    }
    const auto result = solve_pose(camera, object, keypoints);
    std::cout << std::setprecision(17)
              << "{\"synthetic\":true,\"frame\":\"camera_right_down_forward\","
                 "\"unit\":\"m\",\"status\":\""
              << pose_status_name(result.status)
              << "\",\"inliers\":" << result.inlier_indices.size()
              << ",\"rms_px\":" << result.inlier_rms_px;
    if (result.pose)
    {
        const auto& t = result.pose->translation_m;
        std::cout << ",\"translation_m\":[" << t[0] << ',' << t[1] << ',' << t[2]
                  << "],\"rotation_row_major\":[";
        for (std::size_t i = 0; i < 9; ++i)
        {
            if (i)
            {
                std::cout << ',';
            }
            std::cout << result.pose->rotation[i];
        }
        std::cout << ']';
    }
    std::cout << "}\n";
    return result.pose ? 0 : 1;
}
