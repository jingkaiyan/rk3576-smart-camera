#include "scene_motion.hpp"
#include "detection_worker.hpp"
#include <iostream>
#include <chrono>
#include <thread>
#include <limits>
#include <stdexcept>

namespace
{
void require(bool value, const char* reason)
{
    if (!value)
        throw std::runtime_error(reason);
}

rkrobot::DetectionImage flat(std::uint64_t time, unsigned char level = 70)
{
    rkrobot::DetectionImage image;
    image.input_ns = time;
    image.luma.fill(level);
    return image;
}

void square(rkrobot::DetectionImage& image, int x, int y)
{
    for (int row = y; row < y + 8; ++row)
        for (int col = x; col < x + 8; ++col)
            image.luma[row * image.side + col] = 180;
}
}

int main()
{
    try
    {
        using namespace rkrobot;
        SceneMotionDetector detector;
        require(!detector.update(flat(1'000'000'000)).ready, "first frame has no motion reference");
        auto motion = detector.update(flat(1'100'000'000));
        require(motion.ready && motion.regions.empty(), "stationary scene reported as moving");
        auto image = flat(1'200'000'000);
        square(image, 24, 40);
        motion = detector.update(image);
        require(motion.ready && !motion.scene_change && motion.regions.size() == 1,
                "unknown moving object was not found");
        const auto box = motion.regions.front();
        require(box.x <= 24.f / 128 && box.y <= 40.f / 128
                && box.x + box.width >= 32.f / 128 && box.y + box.height >= 48.f / 128,
                "motion coordinates do not enclose changed pixels");
        image.input_ns += 100'000'000;
        require(detector.update(image).regions.empty(), "stopped object kept a motion alarm");
        motion = detector.update(flat(1'400'000'000, 100));
        require(motion.scene_change && motion.regions.empty(), "lighting jump created object boxes");
        motion = detector.update(flat(1'500'000'000, 100));
        require(motion.scene_change && motion.regions.empty(), "scene did not settle after exposure jump");
        detector.update(flat(1'600'000'000, 100));
        motion = detector.update(flat(1'700'000'000, 100));
        require(!motion.scene_change && motion.regions.empty(), "lighting transition failed to recover");
        image = flat(1'800'000'000, 100);
        for (unsigned i = 0; i < image.luma.size(); ++i)
            image.luma[i] += i % 3;
        require(detector.update(image).regions.empty(), "small sensor noise produced motion");
        require(!detector.update(flat(1'000'000'000)).ready, "reordered frame retained old motion");
        require(!detector.update(flat(3'000'000'000)).ready, "long gap reused old background");

        SceneMotionDetector shaking;
        auto first = flat(1'000'000'000), second = flat(1'100'000'000);
        for (int y = 0; y < first.side; ++y)
            for (int x = 0; x < first.side; ++x)
            {
                first.luma[y * first.side + x] = (x * 53 + y * 37) % 200;
                second.luma[y * first.side + x] = ((x + 1) * 53 + y * 37) % 200;
            }
        shaking.update(first);
        motion = shaking.update(second);
        require(motion.regions.empty(), "broad camera change became an object");

        // Sparse textured edges: a tiny shake used to stay below the scene-change
        // threshold and generate many disconnected false boxes.
        auto texture = flat(1'000'000'000);
        for (int y = 8; y < 120; y += 16)
            for (int x = 8; x < 120; x += 16)
                square(texture, x, y);
        auto translated = [&](int dx, int dy, std::uint64_t time) {
            auto moved = flat(time);
            for (int y = 4; y < 124; ++y)
                for (int x = 4; x < 124; ++x)
                    moved.luma[y * 128 + x] = texture.luma[(y + dy) * 128 + x + dx];
            return moved;
        };
        for (int dy = -3; dy <= 3; ++dy)
            for (int dx = -3; dx <= 3; ++dx)
            {
                SceneMotionDetector stable;
                stable.update(texture);
                if (!stable.update(translated(dx, dy, 1'100'000'000)).regions.empty())
                    throw std::runtime_error("shake false boxes dx=" + std::to_string(dx)
                                             + " dy=" + std::to_string(dy));
            }
        SceneMotionDetector fractional;
        fractional.update(texture);
        auto half_pixel = texture;
        half_pixel.input_ns += 100'000'000;
        for (int y = 4; y < 124; ++y)
            for (int x = 4; x < 124; ++x)
                half_pixel.luma[y * 128 + x] =
                    (int(texture.luma[y * 128 + x]) + texture.luma[y * 128 + x + 1]) / 2;
        require(fractional.update(half_pixel).regions.empty(),
                "subpixel camera shake emitted false regions");
        SceneMotionDetector foreground;
        foreground.update(texture);
        image = translated(2, -1, 1'100'000'000);
        square(image, 58, 58);
        motion = foreground.update(image);
        require(motion.regions.empty() && motion.scene_change,
                "unreliable moving camera reference emitted motion regions");
        image.input_ns += 100'000'000;
        require(foreground.update(image).regions.empty(), "settling reference emitted stale regions");
        image.input_ns += 100'000'000; foreground.update(image);
        image.input_ns += 100'000'000;
        require(!foreground.update(image).scene_change, "stable camera failed to recover");
        image.input_ns += 100'000'000;
        square(image, 88, 58);
        require(!foreground.update(image).regions.empty(), "stable camera lost local motion");

        SceneMotionDetector large_foreground;
        large_foreground.update(flat(1'000'000'000));
        auto hand = flat(1'100'000'000);
        for (int y = 34; y < 94; ++y)
            for (int x = 34; x < 94; ++x)
                hand.luma[y * 128 + x] = 180;
        motion = large_foreground.update(hand);
        require(!motion.scene_change && !motion.regions.empty(),
                "large foreground crossing all quadrants was suppressed as camera shake");
        for (int step = 0; step < 6; ++step)
        {
            hand.input_ns += 100'000'000;
            hand.luma[60 * 128 + 34 + step] = 70;
            motion = large_foreground.update(hand);
            require(!motion.scene_change, "local motion kept renewing the camera settling timer");
        }

        SceneMotionDetector crowded;
        crowded.update(flat(1'000'000'000));
        image = flat(1'100'000'000);
        for (int i = 0; i < 10; ++i)
            square(image, 3 + (i % 5) * 24, 10 + (i / 5) * 50);
        require(crowded.update(image).regions.size() == 8, "motion region count is not bounded");

        {
            SceneMotionWorker worker;
            auto next = flat(1'000'000'000);
            require(!worker.submit(next).ready, "async worker returned uninitialized motion");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            next.input_ns += 100'000'000;
            worker.submit(next);
            SceneMotion async;
            for (int attempt = 0; attempt < 200; ++attempt)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                async = worker.submit(next);
                if (async.ready)
                    break;
            }
            require(async.ready && async.regions.empty(), "async worker failed to publish stationary result");
            next.input_ns += 1'000'000'000;
            require(!worker.submit(next).ready, "async worker exposed stale motion");
        }

        DetectionSnapshot result;
        result.active = result.ready = true;
        result.frames = result.input_ns = 1;
        result.frame_age_ms = 80;
        require(detection_result_usable(result, 30, 100), "fresh empty result is valid");
        require(detection_result_usable(result, 30, 170), "250ms boundary rejected");
        require(!detection_result_usable(result, 30, 171), "stale result remained valid");
        require(!detection_result_usable(result, 0, 0), "paused inference remained valid");
        result.error = "NPU stopped";
        require(!detection_result_usable(result, 30, 0), "model failure remained valid");
        result.error.clear(); result.ready = false;
        require(!detection_result_usable(result, 30, 0), "model startup treated as clear scene");
        result.ready = true; result.input_ns = 0;
        require(!detection_result_usable(result, 30, 0), "missing timestamp accepted");
        result.input_ns = 1; result.frame_age_ms = std::numeric_limits<double>::quiet_NaN();
        require(!detection_result_usable(result, 30, 0), "invalid age accepted");
        std::cout << "Motion localization, scene-change suppression, expiry and result validity passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
