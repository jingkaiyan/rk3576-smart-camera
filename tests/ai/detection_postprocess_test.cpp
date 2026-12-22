#include "object_detection.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
void require(bool value, const char* message)
{
    if (!value)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main()
{
    try
    {
        std::vector<rkrobot::Detection> scoped{
            {.1f, .1f, .2f, .3f, .9f, 0},
            {.3f, .3f, .2f, .2f, .9f, 56},
            {.4f, .4f, .2f, .2f, .8f, 62}};
        rkrobot::retain_person_detections(scoped);
        require(scoped.size() == 1 && scoped.front().category == 0
                    && scoped.front().score == .9f,
                "Person scope retained static semantic classes or altered person confidence");
        scoped = {{.1f, .1f, .2f, .2f, .8f, 56}};
        rkrobot::retain_person_detections(scoped);
        require(scoped.empty(), "No-person result retained a static class");

        constexpr int points = 8400;
        std::vector<float> scores(80 * points), boxes(4 * points);
        // Two overlapping one-to-one predictions MUST survive; YOLO26 has no NMS.
        scores[0] = .9f;
        scores[1] = .8f;
        for (int i = 0; i < 2; ++i)
        {
            boxes[i] = 64;
            boxes[points + i] = 176;
            boxes[2 * points + i] = 320;
            boxes[3 * points + i] = 500;
        }
        auto result = rkrobot::decode_yolo26(
            scores.data(), scores.size(), boxes.data(), boxes.size(), 16.f / 9);
        require(result.size() == 2, "one-to-one outputs were suppressed");
        require(std::abs(result[0].x - .1f) < .0001f, "horizontal mapping wrong");
        require(std::abs(result[0].y - .1f) < .0001f, "letterbox padding not removed");
        require(std::abs(result[0].height - .9f) < .0001f, "vertical clipping wrong");
        // Padding-only and NaN boxes must never appear on the live video.
        boxes[points] = 0;
        boxes[3 * points] = 100;
        scores[1] = std::numeric_limits<float>::quiet_NaN();
        result = rkrobot::decode_yolo26(
            scores.data(), scores.size(), boxes.data(), boxes.size(), 16.f / 9);
        require(result.empty(), "invalid or padding-only boxes accepted");
        bool rejected = false;
        try
        {
            rkrobot::decode_yolo26(scores.data(), 4, boxes.data(), boxes.size(), 1);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "malformed tensor accepted");
        // Adversarial high scores must be bounded and sorted.
        for (int i = 0; i < 100; ++i)
        {
            scores[i] = .5f + i / 200.f;
            boxes[i] = 10;
            boxes[points + i] = 20;
            boxes[2 * points + i] = 40;
            boxes[3 * points + i] = 60;
        }
        result =
            rkrobot::decode_yolo26(scores.data(), scores.size(), boxes.data(), boxes.size(), 1);
        require(result.size() == 64 && result.front().score > result.back().score,
                "Top-K budget failed");
        std::vector<std::int8_t> quant_scores(80 * points, -128), quant_boxes(4 * points, -128);
        quant_scores[5 * points] = 127; // A quantized probability of exactly one must survive.
        quant_scores[1] = 114;
        for (int i = 0; i < 2; ++i)
        {
            quant_boxes[i] = -112;
            quant_boxes[points + i] = -84;
            quant_boxes[2 * points + i] = -48;
            quant_boxes[3 * points + i] = -3;
        }
        const rkrobot::QuantizedDetectionTensor qs{
            quant_scores.data(), quant_scores.size(), 1.f / 255, -128};
        const rkrobot::QuantizedDetectionTensor qb{
            quant_boxes.data(), quant_boxes.size(), 4.f, -128};
        for (std::size_t i = 0; i < scores.size(); ++i)
        {
            scores[i] = (float(quant_scores[i]) - qs.zero_point) * qs.scale;
        }
        for (std::size_t i = 0; i < boxes.size(); ++i)
        {
            boxes[i] = (float(quant_boxes[i]) - qb.zero_point) * qb.scale;
        }
        const auto reference = rkrobot::decode_yolo26(
            scores.data(), scores.size(), boxes.data(), boxes.size(), 16.f / 9);
        const auto quantized = rkrobot::decode_yolo26_int8(qs, qb, 16.f / 9);
        require(reference.size() == 2 && quantized.size() == reference.size(),
                "INT8 threshold mismatch");
        for (std::size_t i = 0; i < reference.size(); ++i)
        {
            require(reference[i].category == quantized[i].category
                        && std::abs(reference[i].score - quantized[i].score) < .00001f
                        && std::abs(reference[i].x - quantized[i].x) < .00001f
                        && std::abs(reference[i].height - quantized[i].height) < .00001f,
                    "INT8/float geometry mismatch");
        }
        auto invalid = qs;
        invalid.scale = 0;
        rejected = false;
        try
        {
            rkrobot::decode_yolo26_int8(invalid, qb, 1);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected, "Invalid quantization scale accepted");
        const int small_points = rkrobot::detection_point_count(512);
        require(small_points == 5376, "512 head count incorrect");
        std::vector<float> small_scores(80 * small_points), small_boxes(4 * small_points);
        small_scores[0] = .9f;
        small_boxes[0] = 51.2f;
        small_boxes[small_points] = 140.8f;
        small_boxes[2 * small_points] = 256.f;
        small_boxes[3 * small_points] = 342.4f;
        const auto small = rkrobot::decode_yolo26(small_scores.data(),
                                                  small_scores.size(),
                                                  small_boxes.data(),
                                                  small_boxes.size(),
                                                  16.f / 9,
                                                  .4f,
                                                  512);
        require(small.size() == 1 && std::abs(small[0].y - .1f) < .0001f
                    && std::abs(small[0].height - .7f) < .0001f,
                "512 letterbox mapping failed");
        // 352 has a scalar tail after 16-point SIMD groups.
        const int tail_points = rkrobot::detection_point_count(352);
        const int tail = tail_points - 1;
        std::vector<std::int8_t> tail_scores(80 * tail_points, -128);
        std::vector<std::int8_t> tail_boxes(4 * tail_points, -128);
        tail_scores[tail] = 50;
        tail_scores[23 * tail_points + tail] = 50; // Equal scores choose the last class.
        tail_scores[79 * tail_points + tail] = 120; // Probability above one is invalid.
        tail_boxes[tail + 2 * tail_points] = 20;
        tail_boxes[tail + 3 * tail_points] = 20;
        const auto tail_result = rkrobot::decode_yolo26_int8(
            {tail_scores.data(), tail_scores.size(), .01f, 0},
            {tail_boxes.data(), tail_boxes.size(), 1.f, -128}, 1.f, .4f, 352);
        require(tail_result.size() == 1 && tail_result.front().category == 23,
                "INT8 scalar tail changed threshold or score tie behavior");

        rkrobot::DetectionTracker tracker;
        constexpr std::uint64_t start = 1'000'000'000, step = 33'000'000;
        for (int i = 0; i < 6; ++i)
        {
            rkrobot::Detection east{.1f + i * .055f, .3f, .07f, .15f, .9f, 2};
            rkrobot::Detection west{.64f - i * .055f, .3f, .07f, .15f, .85f, 2};
            auto observations = i % 2 ? std::vector<rkrobot::Detection>{west, east}
                                      : std::vector<rkrobot::Detection>{east, west};
            tracker.update(observations, start + std::uint64_t(i) * step);
        }
        const auto future = start + 6 * step;
        tracker.update({}, future); // One missed detector update.
        auto tracked = tracker.boxes_at(future);
        require(tracked.size() == 2 && std::abs(tracked[0].x - .43f) < .02f
                    && std::abs(tracked[1].x - .31f) < .02f,
                "Fast crossing cars must retain independent motion through one missing frame");
        require(tracker.boxes_at(future + 120'000'000).empty(),
                "Old predictions must expire");
        tracker.clear();
        constexpr std::uint64_t frame = 16'666'667;
        const rkrobot::Detection stationary{.2f, .3f, .25f, .4f, .9f, 2};
        tracker.update({stationary}, start);
        rkrobot::DetectionTracker limited;
        auto person = stationary;
        person.category = 0;
        limited.update({person}, start);
        require(limited.boxes_at(start).empty(), "Single person hit must remain tentative");
        limited.update({person}, start + 66'666'667);
        require(limited.boxes_at(start + 80'000'000).size() == 1, "15 fps confirmation lost");
        require(limited.boxes_at(start + 210'000'000).empty(), "Lost person did not expire");
        rkrobot::DetectionTracker slow_tracker;
        constexpr std::uint64_t slow_interval = 250'000'000;
        constexpr std::uint64_t slow_lifetime = 430'000'000;
        slow_tracker.update({stationary}, start, slow_lifetime);
        slow_tracker.update({stationary}, start + slow_interval, slow_lifetime);
        require(slow_tracker.boxes_at(start + 2 * slow_interval, {}, slow_lifetime).size() == 1,
                "A confirmed result must remain visible between 4 FPS samples");
        require(slow_tracker.boxes_at(start + slow_interval + slow_lifetime + 1'000'000,
                                     {}, slow_lifetime).empty(),
                "Expired low-rate boxes must disappear");
        require(tracker.boxes_at(start).empty(), "A single hit must stay hidden");
        tracker.update({stationary}, start + frame);
        for (int i = 2; i < 62; ++i)
        {
            auto jitter = stationary;
            const float offset = i % 2 ? .006f : -.006f;
            jitter.x += offset;
            jitter.y -= offset;
            jitter.width -= offset;
            auto duplicate = jitter;
            duplicate.x += .01f;
            const rkrobot::Detection false_hit{.8f, .3f, .1f, .4f, .7f, 2};
            auto observations = std::vector<rkrobot::Detection>{jitter, duplicate};
            if (i == 20)
            {
                observations.push_back(false_hit);
            }
            const auto time = start + i * frame;
            tracker.update(observations, time);
            const auto output = tracker.boxes_at(time + frame);
            require(output.size() == 1 && std::abs(output[0].x - stationary.x) < .00001f
                        && std::abs(output[0].y - stationary.y) < .00001f
                        && std::abs(output[0].width - stationary.width) < .00001f,
                    "A stationary box must hold its position and size through jitter and duplicates");
        }

        auto moving = stationary;
        std::uint64_t time = start + 62 * frame;
        moving.x += .026f;
        tracker.update({moving}, time);
        tracked = tracker.boxes_at(time + frame);
        require(tracked.size() == 1 && std::abs(tracked[0].x - (moving.x + .026f)) < .008f,
                "A clear first step must follow without waiting for another inference");
        time += frame;
        moving.x -= .035f;
        tracker.update({moving}, time);
        tracked = tracker.boxes_at(time + frame);
        require(tracked.size() == 1 && tracked[0].x < moving.x - .015f,
                "Projection must reverse immediately on a clear change of direction");
        for (int i = 0; i < 8; ++i)
        {
            time += frame;
            moving.x += .02f;
            tracker.update({moving}, time);
        }
        tracked = tracker.boxes_at(time);
        require(tracked.size() == 1 && std::abs(tracked[0].x - moving.x) < .02f,
                "Small sustained movement must release the stationary box");
        for (int i = 0; i < 4; ++i)
        {
            time += frame;
            tracker.update({moving}, time);
        }
        tracked = tracker.boxes_at(time + 2 * frame);
        require(tracked.size() == 1 && std::abs(tracked[0].x - moving.x) < .01f,
                "A stopped target must stop being extrapolated");

        moving.x = .8f;
        moving.width = .1f;
        tracker.update({moving}, start);
        require(tracker.boxes_at(start).empty(), "Timestamp reset must discard old tracks");
        tracker.update({moving}, start + frame);
        tracked = tracker.boxes_at(start + frame);
        require(tracked.size() == 1 && std::abs(tracked[0].x - .8f) < .0001f,
                "A new track must be confirmed after a timestamp reset");
        rkrobot::DetectionImage reference_image{}, target{};
        constexpr int side = rkrobot::DetectionImage::side;
        std::uint32_t random = 23;
        for (int y = 37; y < 77; ++y)
        {
            for (int x = 28; x < 66; ++x)
            {
                random = random * 1664525u + 1013904223u;
                reference_image.luma[y * side + x] = random >> 24;
            }
        }
        const rkrobot::Detection textured{28.f / side, 37.f / side, 38.f / side,
                                           40.f / side, .9f, 2};
        for (int shift : {17, -18, 0})
        {
            for (int y = 37; y < 77; ++y)
            {
                for (int x = 28; x < 66; ++x)
                {
                    target.luma[(y + 9) * side + x + shift] = reference_image.luma[y * side + x];
                }
            }
            auto corrected = textured;
            require(rkrobot::locate_detection(reference_image, target, corrected)
                        && std::abs(corrected.x - (textured.x + float(shift) / side)) < .0001f
                        && std::abs(corrected.y - (textured.y + 9.f / side)) < .0001f,
                    "Image-assisted overlay must follow rapid motion and reversal");
            target = {};
        }
        auto occluded = textured;
        require(!rkrobot::locate_detection(reference_image, target, occluded),
                "A hidden target must not produce a visual correction");
        require(!rkrobot::locate_detection(target, target, occluded),
                "A textureless patch must fall back to timestamp prediction");
        for (int y = 37; y < 77; ++y)
        {
            for (int x = 28; x < 66; ++x)
            {
                const auto value = reference_image.luma[y * side + x];
                target.luma[y * side + x - 19] = value;
                target.luma[y * side + x + 19] = value;
            }
        }
        require(!rkrobot::locate_detection(reference_image, target, occluded),
                "Two equally good image matches must not select an arbitrary target");

        std::cout << "YOLO26 geometry, motion prediction, image tracking and expiry passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
