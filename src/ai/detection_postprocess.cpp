#include "object_detection.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rkrobot
{
void retain_person_detections(std::vector<Detection>& boxes)
{
    boxes.erase(std::remove_if(boxes.begin(), boxes.end(),
                               [](const Detection& box) { return box.category != 0; }),
                boxes.end());
}

namespace
{

struct BestScore
{
    int category{-1};
    float score{};
};

void validate_geometry(float aspect, float threshold)
{
    if (!std::isfinite(aspect) || aspect <= 0 || !std::isfinite(threshold) || threshold <= 0
        || threshold >= 1)
    {
        throw std::invalid_argument("Invalid detection geometry");
    }
}

template <class Score, class Box>
std::vector<Detection>
decode_points(Score best_score, Box coordinates, float aspect, int input_size, int points)
{
    const float content_w = aspect >= 1 ? float(input_size) : float(input_size) * aspect;
    const float content_h = aspect >= 1 ? float(input_size) / aspect : float(input_size);
    const float pad_x = (input_size - content_w) / 2;
    const float pad_y = (input_size - content_h) / 2;
    std::vector<Detection> result;
    for (int point = 0; point < points; ++point)
    {
        const auto best = best_score(point);
        if (best.category < 0)
        {
            continue;
        }
        const auto values = coordinates(point);
        const float x1 = values[0], y1 = values[1], x2 = values[2], y2 = values[3];
        if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)
            || x2 <= x1 || y2 <= y1)
        {
            continue;
        }
        const float left = std::clamp((x1 - pad_x) / content_w, 0.f, 1.f);
        const float top = std::clamp((y1 - pad_y) / content_h, 0.f, 1.f);
        const float right = std::clamp((x2 - pad_x) / content_w, 0.f, 1.f);
        const float bottom = std::clamp((y2 - pad_y) / content_h, 0.f, 1.f);
        if (right > left && bottom > top)
        {
            result.push_back({left, top, right - left, bottom - top, best.score, best.category});
        }
    }
    // One-to-one predictions need only thresholding and Top-K, not NMS.
    const auto count = std::min<std::size_t>(64, result.size());
    std::partial_sort(result.begin(),
                      result.begin() + count,
                      result.end(),
                      [](const Detection& a, const Detection& b)
                      {
                          return a.score > b.score;
                      });
    result.resize(count);
    return result;
}
} // namespace

namespace
{
constexpr std::size_t track_budget = 64;

float elapsed_seconds(std::uint64_t time, std::uint64_t origin)
{
    return time >= origin ? float(time - origin) * 1e-9f : -float(origin - time) * 1e-9f;
}
bool duplicate_box(const Detection& a, const Detection& b)
{
    if (a.category != b.category)
    {
        return false;
    }
    const float width = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
    const float height = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
    if (width <= 0 || height <= 0)
    {
        return false;
    }
    const float overlap = width * height;
    return overlap > .82f * (a.width * a.height + b.width * b.height - overlap);
}

bool sustained_step(float step, float previous, float tolerance)
{
    return step * previous > 0 && std::abs(step + previous) > tolerance;
}
} // namespace

bool locate_detection(const DetectionImage& reference,
                      const DetectionImage& target,
                      Detection& box)
{
    constexpr int side = DetectionImage::side;
    constexpr int rows = 6, cols = 6, samples = rows * cols;
    constexpr int radius = 20, grid = 2 * radius + 1;
    const int left = int((box.x + .15f * box.width) * side);
    const int top = int((box.y + .15f * box.height) * side);
    const int right = int((box.x + .85f * box.width) * side);
    const int bottom = int((box.y + .85f * box.height) * side);
    if (left < 0 || top < 0 || right >= side || bottom >= side
        || right - left < cols - 1 || bottom - top < rows - 1)
    {
        return false;
    }

    std::array<int, samples> offsets{}, values{};
    int total = 0;
    for (int y = 0; y < rows; ++y)
    {
        for (int x = 0; x < cols; ++x)
        {
            const int i = y * cols + x;
            offsets[i] = (top + y * (bottom - top) / (rows - 1)) * side
                         + left + x * (right - left) / (cols - 1);
            values[i] = reference.luma[offsets[i]];
            total += values[i];
        }
    }
    int contrast = 0;
    for (int value : values)
    {
        contrast += std::abs(value - total / samples);
    }
    if (contrast < 12 * samples)
    {
        return false;
    }

    const int min_x = std::max(-radius, -left);
    const int max_x = std::min(radius, side - 1 - right);
    const int min_y = std::max(-radius, -top);
    const int max_y = std::min(radius, side - 1 - bottom);
    std::array<int, grid * grid> costs;
    int best = 256 * samples, best_x = 0, best_y = 0;
    const auto index = [](int x, int y) { return (y + radius) * grid + x + radius; };
    for (int y = min_y; y <= max_y; ++y)
    {
        for (int x = min_x; x <= max_x; ++x)
        {
            const int shift = y * side + x;
            int error = 0;
            for (int i = 0; i < samples; ++i)
            {
                error += std::abs(values[i] - target.luma[offsets[i] + shift]);
            }
            costs[index(x, y)] = error;
            if (error < best)
            {
                best = error;
                best_x = x;
                best_y = y;
            }
        }
    }
    if (best > 22 * samples)
    {
        return false;
    }
    // Reject repetitions, occlusion and ambiguous matches away from the winning peak.
    for (int y = min_y; y <= max_y; ++y)
    {
        for (int x = min_x; x <= max_x; ++x)
        {
            if ((std::abs(x - best_x) > 2 || std::abs(y - best_y) > 2)
                && costs[index(x, y)] <= best + 3 * samples)
            {
                return false;
            }
        }
    }
    if (std::abs(best_x) > 1 || std::abs(best_y) > 1)
    {
        box.x += float(best_x) / side;
        box.y += float(best_y) / side;
    }
    return true;
}

void DetectionTracker::clear()
{
    tracks_.clear();
    last_input_ns_ = 0;
}

void DetectionTracker::update(const std::vector<Detection>& observations,
                              std::uint64_t input_ns,
                              std::uint64_t lifetime_ns)
{
    if (!input_ns || (last_input_ns_ && (input_ns <= last_input_ns_
                                         || input_ns - last_input_ns_ > lifetime_ns)))
    {
        clear();
    }
    if (!input_ns)
    {
        return;
    }
    last_input_ns_ = input_ns;
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [input_ns, lifetime_ns](const Track& track)
                                 {
                                     const auto oldest = track.confirmed || lifetime_ns > 120'000'000
                                                             ? lifetime_ns : 100'000'000;
                                     return input_ns - track.updated_ns > oldest;
                                 }),
                  tracks_.end());

    struct Pair
    {
        std::size_t track, observation;
        float cost;
    };
    std::vector<Pair> pairs;
    const auto count = std::min(track_budget, observations.size());
    for (std::size_t i = 0; i < tracks_.size(); ++i)
    {
        const auto& track = tracks_[i];
        const auto& old = track.box;
        const auto dt = elapsed_seconds(input_ns, track.updated_ns);
        const auto x = old.x + old.width / 2 + track.vx * dt;
        const auto y = old.y + old.height / 2 + track.vy * dt;
        for (std::size_t j = 0; j < count; ++j)
        {
            const auto& box = observations[j];
            if (box.category != old.category)
            {
                continue;
            }
            const auto w = std::max({old.width, box.width, .025f});
            const auto h = std::max({old.height, box.height, .025f});
            const auto dx = std::abs(box.x + box.width / 2 - x) / w;
            const auto dy = std::abs(box.y + box.height / 2 - y) / h;
            const auto shape = std::abs(box.width - old.width) / w
                               + std::abs(box.height - old.height) / h;
            // Motion prediction allows matching even when raw boxes no longer overlap.
            if (dx <= 1.25f && dy <= 1.0f && shape <= .85f)
            {
                pairs.push_back({i, j, dx * dx + dy * dy + shape * .3f});
            }
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(),
                     [](const Pair& a, const Pair& b) { return a.cost < b.cost; });
    std::vector<bool> used_track(tracks_.size()), used_observation(count);
    std::vector<std::size_t> accepted;
    accepted.reserve(count);
    for (const auto& pair : pairs)
    {
        if (used_track[pair.track] || used_observation[pair.observation])
        {
            continue;
        }
        used_track[pair.track] = used_observation[pair.observation] = true;
        auto& track = tracks_[pair.track];
        auto& box = track.box;
        const auto& incoming = observations[pair.observation];
        const auto dt = elapsed_seconds(input_ns, track.updated_ns);
        const float measured_x = incoming.x + incoming.width / 2;
        const float measured_y = incoming.y + incoming.height / 2;
        const float dx = measured_x - track.measured_x;
        const float dy = measured_y - track.measured_y;
        const float tolerance_x = std::max(.007f, box.width * .08f);
        const float tolerance_y = std::max(.007f, box.height * .08f);
        const float anchor_x = box.x + box.width / 2;
        const float anchor_y = box.y + box.height / 2;
        const bool fast = (std::abs(dx) > tolerance_x
                           && std::abs(measured_x - anchor_x) > tolerance_x)
                          || (std::abs(dy) > tolerance_y
                              && std::abs(measured_y - anchor_y) > tolerance_y);
        const bool steady = sustained_step(dx, track.previous_dx, tolerance_x)
                            || sustained_step(dy, track.previous_dy, tolerance_y);
        const bool was_moving = track.moving;
        if (fast || steady)
        {
            track.moving = true;
            track.quiet_updates = 0;
        }
        else if (track.moving && ++track.quiet_updates >= 2)
        {
            track.moving = false;
        }

        float cx = anchor_x;
        float cy = anchor_y;
        if (track.moving)
        {
            const auto advance = [dt, was_moving](float& center, float& speed, float measured,
                                                   float step, float tolerance)
            {
                const float interval = std::max(.01f, dt);
                const bool reversed = step * speed < 0 && std::abs(step) > .5f * tolerance;
                if (!was_moving || reversed)
                {
                    center = measured;
                    // The first observed step is a better velocity estimate than the old anchor.
                    speed = (reversed ? .75f : 1.f) * step / interval;
                }
                else
                {
                    const float predicted = center + speed * dt;
                    const float residual = measured - predicted;
                    center = predicted + .85f * residual;
                    speed += .35f * residual / interval;
                }
                speed = std::clamp(speed, -4.f, 4.f);
            };
            advance(cx, track.vx, measured_x, dx, tolerance_x);
            advance(cy, track.vy, measured_y, dy, tolerance_y);
        }
        else
        {
            track.vx = 0;
            track.vy = 0;
            // Preserve the displayed center while measurements fluctuate inside its deadband.
            if (was_moving || std::abs(measured_x - cx) > tolerance_x)
            {
                cx += (was_moving ? .85f : .3f) * (measured_x - cx);
            }
            if (was_moving || std::abs(measured_y - cy) > tolerance_y)
            {
                cy += (was_moving ? .85f : .3f) * (measured_y - cy);
            }
        }
        if (track.moving || std::abs(incoming.width - box.width) > tolerance_x)
        {
            box.width += .35f * (incoming.width - box.width);
        }
        if (track.moving || std::abs(incoming.height - box.height) > tolerance_y)
        {
            box.height += .35f * (incoming.height - box.height);
        }
        box.x = cx - box.width / 2;
        box.y = cy - box.height / 2;
        box.score = incoming.score;
        track.updated_ns = input_ns;
        track.measured_x = measured_x;
        track.measured_y = measured_y;
        track.previous_dx = dx;
        track.previous_dy = dy;
        track.confirmed = true;
        accepted.push_back(pair.observation);
    }
    for (std::size_t i = 0; i < count && tracks_.size() < track_budget; ++i)
    {
        if (used_observation[i])
        {
            continue;
        }
        const auto& box = observations[i];
        const bool duplicate = std::any_of(accepted.begin(), accepted.end(), [&](std::size_t j)
                                          { return duplicate_box(box, observations[j]); });
        if (!duplicate)
        {
            tracks_.push_back({box, input_ns, box.x + box.width / 2, box.y + box.height / 2});
            accepted.push_back(i);
        }
    }
}

std::vector<Detection> DetectionTracker::boxes_at(std::uint64_t input_ns,
                                                  const Locate& locate,
                                                  std::uint64_t lifetime_ns) const
{
    const auto target = input_ns ? input_ns : last_input_ns_;
    std::vector<Detection> result;
    for (const auto& track : tracks_)
    {
        const auto dt = elapsed_seconds(target, track.updated_ns);
        if (!track.confirmed || dt > lifetime_ns / 1e9f || dt < -.06f)
        {
            continue;
        }
        auto box = track.box;
        if (!locate || !locate(box, track.updated_ns))
        {
            const auto prediction = std::clamp(dt, -.04f, .085f);
            box.x += prediction * track.vx;
            box.y += prediction * track.vy;
        }
        const auto right = std::min(1.f, box.x + box.width);
        const auto bottom = std::min(1.f, box.y + box.height);
        box.x = std::max(0.f, box.x);
        box.y = std::max(0.f, box.y);
        box.width = right - box.x;
        box.height = bottom - box.y;
        if (box.width > 0 && box.height > 0)
        {
            result.push_back(box);
        }
    }
    return result;
}

int detection_point_count(int input_size)
{
    if (input_size < 320 || input_size > 640 || input_size % 32)
    {
        throw std::invalid_argument("Detection input must be a square multiple of 32 in 320..640");
    }
    return (input_size / 8) * (input_size / 8) + (input_size / 16) * (input_size / 16)
           + (input_size / 32) * (input_size / 32);
}

std::vector<Detection> decode_yolo26(const float* scores,
                                     std::size_t score_count,
                                     const float* boxes,
                                     std::size_t box_count,
                                     float aspect,
                                     float threshold,
                                     int input_size)
{
    const int points = detection_point_count(input_size);
    validate_geometry(aspect, threshold);
    if (!scores || !boxes || score_count != std::size_t(80 * points)
        || box_count != std::size_t(4 * points))
    {
        throw std::invalid_argument("Invalid YOLO26 float tensors");
    }
    const auto best_score = [scores, threshold, points](int point)
    {
        BestScore best{-1, threshold};
        for (int category = 0; category < 80; ++category)
        {
            const float value = scores[category * points + point];
            if (std::isfinite(value) && value >= best.score && value <= 1)
            {
                best = {category, value};
            }
        }
        return best;
    };
    const auto coordinates = [boxes, points](int point)
    {
        return std::array<float, 4>{boxes[point],
                                    boxes[points + point],
                                    boxes[2 * points + point],
                                    boxes[3 * points + point]};
    };
    return decode_points(best_score, coordinates, aspect, input_size, points);
}

std::vector<Detection> decode_yolo26_int8(const QuantizedDetectionTensor& scores,
                                          const QuantizedDetectionTensor& boxes,
                                          float aspect,
                                          float threshold,
                                          int input_size)
{
    const int points = detection_point_count(input_size);
    validate_geometry(aspect, threshold);
    const auto valid = [](const QuantizedDetectionTensor& tensor, std::size_t count)
    {
        return tensor.data && tensor.elements == count && std::isfinite(tensor.scale)
               && tensor.scale > 0;
    };
    if (!valid(scores, 80 * points) || !valid(boxes, 4 * points))
    {
        throw std::invalid_argument("Invalid YOLO26 quantized tensors");
    }
    // Reject most background scores in integer space; dequantize only selected
    // probabilities and coordinates rather than materializing 2.8 MiB of floats.
    int lower = 128, upper = -129;
    for (int value = -128; value <= 127; ++value)
    {
        const float probability = (float(value) - scores.zero_point) * scores.scale;
        if (std::isfinite(probability) && probability >= threshold && probability <= 1)
        {
            lower = std::min(lower, value);
            upper = std::max(upper, value);
        }
    }
    if (lower > upper)
    {
        return {};
    }

    constexpr std::uint8_t no_category = 255;
    std::vector<std::int8_t> best_values(points, -128);
    std::vector<std::uint8_t> categories(points, no_category);
    for (std::uint8_t category = 0; category < 80; ++category)
    {
        const auto* row = scores.data + category * points;
        int point = 0;
#if defined(__aarch64__)
        const auto minimum = vdupq_n_s8(static_cast<std::int8_t>(lower));
        const auto maximum = vdupq_n_s8(static_cast<std::int8_t>(upper));
        const auto label = vdupq_n_u8(category);
        for (; point + 16 <= points; point += 16)
        {
            const auto values = vld1q_s8(row + point);
            const auto old_scores = vld1q_s8(best_values.data() + point);
            const auto allowed = vandq_u8(vcgeq_s8(values, minimum), vcleq_s8(values, maximum));
            const auto take = vandq_u8(allowed, vcgeq_s8(values, old_scores));
            vst1q_s8(best_values.data() + point, vbslq_s8(take, values, old_scores));
            const auto old_labels = vld1q_u8(categories.data() + point);
            vst1q_u8(categories.data() + point, vbslq_u8(take, label, old_labels));
        }
#endif
        for (; point < points; ++point)
        {
            const auto value = row[point];
            if (value >= lower && value <= upper && value >= best_values[point])
            {
                best_values[point] = value;
                categories[point] = category;
            }
        }
    }
    const auto best_score = [&](int point)
    {
        const auto category = categories[point];
        if (category == no_category)
        {
            return BestScore{};
        }
        return BestScore{category, (float(best_values[point]) - scores.zero_point) * scores.scale};
    };
    const auto coordinates = [&](int point)
    {
        std::array<float, 4> result{};
        for (int channel = 0; channel < 4; ++channel)
        {
            result[channel] =
                (float(boxes.data[channel * points + point]) - boxes.zero_point) * boxes.scale;
        }
        return result;
    };
    return decode_points(best_score, coordinates, aspect, input_size, points);
}
} // namespace rkrobot
