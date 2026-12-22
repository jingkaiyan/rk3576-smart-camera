#include "thread_policy.hpp"
#include "scene_motion.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <queue>
#include <cstdlib>
#include <fstream>

namespace rkrobot
{
SceneMotion SceneMotionDetector::update(const DetectionImage& input)
{
    constexpr int side = DetectionImage::side;
    constexpr int pixels = side * side;
    auto image = input;
    // Suppress fine edge phase changes before frame differencing.
    for (int y = 1; y < side - 1; ++y)
        for (int x = 1; x < side - 1; ++x)
        {
            unsigned sum = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    sum += input.luma[(y + dy) * side + x + dx]
                        * (dy == 0 ? 2 : 1) * (dx == 0 ? 2 : 1);
            image.luma[y * side + x] = sum / 16;
        }
    constexpr std::uint64_t interval = 100'000'000;
    constexpr std::uint64_t reset_gap = 500'000'000;
    if (!image.input_ns || !reference_.input_ns || image.input_ns <= reference_.input_ns
        || image.input_ns - reference_.input_ns > reset_gap)
    {
        reference_ = image;
        latest_ = {};
        settle_until_ns_ = 0;
        return latest_;
    }
    if (image.input_ns - reference_.input_ns < interval)
    {
        return latest_;
    }

    // Explicit opt-in, bounded diagnostic capture for replaying field failures.
    static const char* trace_dir = std::getenv("RKROBOT_MOTION_TRACE_DIR");
    static unsigned trace_frames = 0;
    if (trace_dir && trace_frames < 96)
    {
        std::ofstream frame(std::string(trace_dir) + "/" + std::to_string(image.input_ns) + ".pgm",
                            std::ios::binary);
        frame << "P5\n128 128\n255\n";
        frame.write(reinterpret_cast<const char*>(image.luma.data()), image.luma.size());
        ++trace_frames;
    }

    // A uniform exposure offset should not create a box around the whole picture.
    std::array<int, 511> histogram{};
    for (int i = 0; i < pixels; ++i)
        ++histogram[int(image.luma[i]) - int(reference_.luma[i]) + 255];
    int count = 0, offset = 0;
    for (int i = 0; i < int(histogram.size()); ++i)
    {
        count += histogram[i];
        if (count >= pixels / 2)
        {
            offset = i - 255;
            break;
        }
    }
    // Small camera translations affect background edges across the picture.
    // Use clipped SAD so a local moving foreground cannot dominate alignment.
    constexpr int border = 4;
    auto alignment_cost = [&](float dx, float dy, int quadrant, float angle = 0)
    {
        int cost = 0, samples = 0;
        const float cosine = std::cos(angle), sine = std::sin(angle);
        for (int y = border; y < side - border; y += 3)
            for (int x = border; x < side - border; x += 3)
            {
                const int tile = (y >= side / 2) * 2 + (x >= side / 2);
                if (quadrant >= 0 && tile != quadrant)
                    continue;
                const float px = cosine * (x - side / 2) - sine * (y - side / 2) + side / 2 + dx;
                const float py = sine * (x - side / 2) + cosine * (y - side / 2) + side / 2 + dy;
                const int rx = int(std::floor(px)), ry = int(std::floor(py));
                if (rx < 0 || ry < 0 || rx + 1 >= side || ry + 1 >= side)
                    continue;
                const float fx = px - rx, fy = py - ry;
                const float upper = reference_.luma[ry * side + rx] * (1 - fx)
                    + reference_.luma[ry * side + rx + 1] * fx;
                const float lower = reference_.luma[(ry + 1) * side + rx] * (1 - fx)
                    + reference_.luma[(ry + 1) * side + rx + 1] * fx;
                const int difference = int(image.luma[y * side + x])
                    - int(std::lround(upper * (1 - fy) + lower * fy)) - offset;
                cost += std::min(std::abs(difference), 24);
                ++samples;
            }
        return float(cost) / samples;
    };
    float shift_x = 0, shift_y = 0, rotation = 0;
    const float unaligned = alignment_cost(0, 0, -1);
    float best = unaligned;
    constexpr float degree = .01745329252f;
    for (int turn = -4; turn <= 4; ++turn)
        for (int dy = -3; dy <= 3; ++dy)
            for (int dx = -3; dx <= 3; ++dx)
            {
                const float angle = turn * .5f * degree;
                const float cost = alignment_cost(dx, dy, -1, angle);
                if (cost < best)
                {
                    best = cost;
                    shift_x = dx; shift_y = dy; rotation = angle;
                }
            }
    for (int refinement = 0; refinement < 4; ++refinement)
    {
        const float center_x = shift_x, center_y = shift_y, center_angle = rotation;
        const float step = .5f / (1 << refinement);
        for (int turn = -1; turn <= 1; ++turn)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const float x = center_x + dx * step, y = center_y + dy * step;
                    const float angle = center_angle + turn * step * .5f * degree;
                    const float cost = alignment_cost(x, y, -1, angle);
                    if (cost < best)
                    {
                        best = cost;
                        shift_x = x; shift_y = y; rotation = angle;
                    }
                }
    }
    int supporting_tiles = 0;
    for (int tile = 0; tile < 4; ++tile)
        supporting_tiles += alignment_cost(shift_x, shift_y, tile, rotation) + .02f
            < alignment_cost(0, 0, tile) * .99f;
    const bool camera_moving = (shift_x != 0 || shift_y != 0 || rotation != 0)
        && best <= 12 && best + .05f < unaligned * .98f && supporting_tiles >= 3;

    std::array<unsigned char, pixels> changed{}, mask{}, seen{};
    int changed_pixels = 0;
    for (int y = border; y < side - border; ++y)
        for (int x = border; x < side - border; ++x)
        {
            const int i = y * side + x;
            const int reference = y * side + x;
            changed[i] = std::abs(int(image.luma[i]) - int(reference_.luma[reference]) - offset) >= 18;
            changed_pixels += changed[i];
        }
    latest_ = {};
    latest_.input_ns = image.input_ns;
    latest_.ready = true;
    latest_.changed_fraction = float(changed_pixels) / pixels;
    latest_.scene_change = camera_moving || std::abs(offset) >= 20
        || latest_.changed_fraction > .35f;
    if (latest_.scene_change)
        settle_until_ns_ = image.input_ns + 300'000'000;
    reference_ = image;
    if (image.input_ns < settle_until_ns_)
    {
        latest_.scene_change = true;
        return latest_;
    }
    if (latest_.scene_change)
        return latest_;

    // Connect nearby changed edges, rejecting isolated sensor-noise pixels.
    for (int y = 1; y < side - 1; ++y)
    {
        for (int x = 1; x < side - 1; ++x)
        {
            int neighbors = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    neighbors += changed[(y + dy) * side + x + dx];
            mask[y * side + x] = neighbors >= 2;
        }
    }
    for (int start = 0; start < pixels; ++start)
    {
        if (!mask[start] || seen[start])
            continue;
        std::queue<int> pending;
        pending.push(start);
        seen[start] = 1;
        int left = side, top = side, right = 0, bottom = 0, area = 0;
        while (!pending.empty())
        {
            const int index = pending.front();
            pending.pop();
            const int x = index % side, y = index / side;
            left = std::min(left, x); right = std::max(right, x);
            top = std::min(top, y); bottom = std::max(bottom, y);
            ++area;
            for (int dy = -1; dy <= 1; ++dy)
            {
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || nx >= side || ny < 0 || ny >= side)
                        continue;
                    const int next = ny * side + nx;
                    if (mask[next] && !seen[next])
                    {
                        seen[next] = 1;
                        pending.push(next);
                    }
                }
            }
        }
        if (area >= 64 && right - left >= 5 && bottom - top >= 5)
        {
            latest_.regions.push_back({float(left) / side, float(top) / side,
                float(right - left + 1) / side, float(bottom - top + 1) / side, 0, -1});
        }
    }
    std::sort(latest_.regions.begin(), latest_.regions.end(), [](const Detection& a, const Detection& b)
    {
        return a.width * a.height > b.width * b.height;
    });
    if (latest_.regions.size() > 8)
        latest_.regions.resize(8);
    return latest_;
}
SceneMotionWorker::SceneMotionWorker() : thread_([this] { threads::apply(threads::Role::Perception); run(); })
{
}

SceneMotionWorker::~SceneMotionWorker()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        pending_.reset();
    }
    changed_.notify_one();
    thread_.join();
}

SceneMotion SceneMotionWorker::submit(const DetectionImage& image)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (image.input_ns > submitted_ns_)
    {
        pending_ = image;
        submitted_ns_ = image.input_ns;
        changed_.notify_one();
    }
    if (image.input_ns < latest_.input_ns
        || image.input_ns - latest_.input_ns > 250'000'000)
        return {};
    return latest_;
}

void SceneMotionWorker::run()
{
    SceneMotionDetector detector;
    for (;;)
    {
        DetectionImage image;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait(lock, [this] { return stopping_ || pending_.has_value(); });
            if (stopping_)
                return;
            image = *pending_;
            pending_.reset();
        }
        auto result = detector.update(image);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            latest_ = std::move(result);
        }
    }
}
} // namespace rkrobot
