#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace
{
using Time = std::uint64_t;

struct Event
{
    std::string name;
    std::string fields;
    Time time;
    int pid;
    unsigned cpu;
};

struct Buffer
{
    std::string owner;
    unsigned index;
    Time timestamp;
};

struct Frame
{
    unsigned sequence;
    Buffer buffer;
    int pid;
    std::optional<Time> done;
    Time core_dequeue;
    Time ioctl_dequeue;
    std::optional<Time> returned;
};

using BufferKey = std::tuple<std::string, unsigned, Time>;
using DequeueKey = std::tuple<int, unsigned, Time>;

std::string field(const Event& event, const std::string& name)
{
    // This single-threaded CLI reuses field expressions across thousands of events.
    static std::map<std::string, std::regex> expressions;
    const auto expression =
        expressions.try_emplace(name, "\\b" + name + "\\s*=\\s*([^,\\s]+)").first;
    std::smatch match;
    if (!std::regex_search(event.fields, match, expression->second))
    {
        throw std::runtime_error(event.name + " missing field " + name);
    }
    return match[1];
}

Time number(const Event& event, const std::string& name)
{
    return std::stoull(field(event, name));
}

Time trace_time(std::string text)
{
    const auto point = text.find('.');
    const auto seconds = std::stoull(text.substr(0, point));
    auto fraction = text.substr(point + 1);
    if (fraction.size() > 9)
    {
        throw std::runtime_error("Trace precision exceeds nanoseconds");
    }
    fraction.resize(9, '0');
    return seconds * 1000000000ULL + std::stoull(fraction);
}

std::vector<Event> read_events(const std::string& path)
{
    std::ifstream input(path);
    if (!input)
    {
        throw std::runtime_error("Cannot open trace file");
    }
    const std::regex prefix(
        R"(-([0-9]+)\s+\[([0-9]+)\]\s+\S+\s+([0-9]+\.[0-9]+):\s+([a-z0-9_]+):\s*(.*))");
    const std::set<std::string> names{"vb2_buf_done",
                                      "vb2_dqbuf",
                                      "v4l2_dqbuf",
                                      "v4l2_qbuf",
                                      "sched_wakeup",
                                      "sched_switch",
                                      "irq_handler_entry",
                                      "irq_handler_exit",
                                      "rkisp_frame_stage"};
    std::vector<Event> events;
    bool monotonic_clock = false;
    std::string line;
    while (std::getline(input, line))
    {
        if (line == "# trace_clock: mono")
        {
            monotonic_clock = true;
        }
        if (line.empty() || line[0] == '#')
        {
            continue;
        }
        std::smatch match;
        if (std::regex_search(line, match, prefix) && names.count(match[4]))
        {
            events.push_back({match[4],
                              match[5],
                              trace_time(match[3]),
                              std::stoi(match[1]),
                              static_cast<unsigned>(std::stoul(match[2]))});
        }
        else
        {
            for (const auto& name : names)
            {
                if (line.find(name + ":") != std::string::npos)
                {
                    throw std::runtime_error("Malformed relevant trace line");
                }
            }
        }
    }
    if (!monotonic_clock)
    {
        throw std::runtime_error("Capture must declare trace_clock: mono");
    }
    std::stable_sort(events.begin(),
                     events.end(),
                     [](const Event& a, const Event& b)
                     {
                         return a.time < b.time;
                     });
    return events;
}

unsigned verify_stats(const std::string& path)
{
    std::ifstream input(path);
    std::map<std::string, unsigned> counts;
    const std::regex pattern(R"(^(overrun|commit overrun|dropped events):\s*([0-9]+))");
    std::string line;
    while (std::getline(input, line))
    {
        std::smatch match;
        if (std::regex_search(line, match, pattern))
        {
            if (std::stoull(match[2]) != 0)
            {
                throw std::runtime_error("Trace lost events: " + match[1].str());
            }
            ++counts[match[1]];
        }
    }
    const auto cpus = counts["overrun"];
    if (!cpus || counts["commit overrun"] != cpus || counts["dropped events"] != cpus)
    {
        throw std::runtime_error("Missing per-CPU trace loss statistics");
    }
    return cpus;
}

void distribution(const char* name, std::vector<double> values)
{
    std::cout << ",\"" << name << "\":{\"samples\":" << values.size();
    if (!values.empty())
    {
        std::sort(values.begin(), values.end());
        const auto quantile = [&](double p)
        {
            return values[static_cast<std::size_t>(std::ceil(p * values.size())) - 1];
        };
        std::cout << ",\"min_ms\":" << values.front() << ",\"p50_ms\":" << quantile(0.50)
                  << ",\"p95_ms\":" << quantile(0.95) << ",\"p99_ms\":" << quantile(0.99)
                  << ",\"max_ms\":" << values.back();
    }
    std::cout << '}';
}

void report_irqs(const std::vector<Event>& events)
{
    struct Irq
    {
        std::map<unsigned, unsigned> entries_by_cpu;
        std::vector<double> durations;
        unsigned leading_exits{}, trailing_entries{};
    };

    std::map<unsigned, Irq> irqs;
    std::map<std::pair<unsigned, unsigned>, Time> active;
    for (const auto& event : events)
    {
        if (event.name != "irq_handler_entry" && event.name != "irq_handler_exit")
        {
            continue;
        }
        const auto irq_number = static_cast<unsigned>(number(event, "irq"));
        auto& irq = irqs[irq_number];
        const auto key = std::make_pair(event.cpu, irq_number);
        if (event.name == "irq_handler_entry")
        {
            if (!active.emplace(key, event.time).second)
            {
                throw std::runtime_error("Repeated IRQ entry on one CPU");
            }
            ++irq.entries_by_cpu[event.cpu];
        }
        else if (const auto entry = active.find(key); entry != active.end())
        {
            // CPU-observed handler interval, including any nested interruptions.
            irq.durations.push_back((event.time - entry->second) / 1e6);
            active.erase(entry);
        }
        else
        {
            ++irq.leading_exits;
        }
    }
    for (const auto& entry : active)
    {
        ++irqs[entry.first.second].trailing_entries;
    }
    std::cout << ",\"irqs\":[";
    bool comma = false;
    for (const auto& [number, irq] : irqs)
    {
        if (comma)
        {
            std::cout << ',';
        }
        comma = true;
        std::cout << "{\"irq\":" << number << ",\"entries_by_cpu\":[";
        bool cpu_comma = false;
        for (const auto& [cpu, entries] : irq.entries_by_cpu)
        {
            if (cpu_comma)
            {
                std::cout << ',';
            }
            cpu_comma = true;
            std::cout << "{\"cpu\":" << cpu << ",\"entries\":" << entries << '}';
        }
        std::cout << "],\"leading_exits\":" << irq.leading_exits
                  << ",\"trailing_entries\":" << irq.trailing_entries;
        distribution("handler_interval", irq.durations);
        std::cout << '}';
    }
    std::cout << ']';
}

void report_isp_stages(const std::vector<Event>& events,
                       const std::vector<Frame>& frames,
                       const std::string& csv_path)
{
    using StageKey = std::tuple<unsigned, unsigned, Time>;
    using OutputKey = std::tuple<unsigned, unsigned, Time>;
    const std::vector<std::string> order{"raw_queued",
                                         "raw_dequeued",
                                         "readback_kick",
                                         "mi_complete",
                                         "tasklet_queued",
                                         "tasklet_run"};
    std::map<StageKey, std::map<std::string, std::vector<const Event*>>> stages;
    std::map<OutputKey, std::vector<StageKey>> outputs;
    std::size_t event_count = 0;
    for (const auto& event : events)
    {
        if (event.name != "rkisp_frame_stage")
        {
            continue;
        }
        ++event_count;
        const auto device = static_cast<unsigned>(number(event, "dev"));
        const auto sequence = static_cast<unsigned>(number(event, "sequence"));
        const auto stamp = number(event, "timestamp");
        const auto name = field(event, "stage");
        const StageKey key{device, sequence, stamp};
        stages[key][name].push_back(&event);
        if (name == "mi_complete")
        {
            outputs[{sequence, static_cast<unsigned>(number(event, "index")), stamp}].push_back(
                key);
        }
    }
    if (!event_count)
    {
        std::cout << ",\"isp_stages\":{\"available\":false}";
        return;
    }

    const std::vector<std::string> metrics{"timestamp_to_raw_queued",
                                           "raw_fifo_wait",
                                           "dequeue_to_kick",
                                           "kick_to_mi_complete",
                                           "mi_to_tasklet_queue",
                                           "tasklet_wait",
                                           "tasklet_run_to_vb2_done",
                                           "vb2_done_to_ioctl_dq"};
    std::vector<std::vector<double>> samples(metrics.size());
    std::vector<bool> complete(frames.size(), false);
    std::ofstream csv(csv_path + ".stages.csv");
    if (!csv)
    {
        throw std::runtime_error("Cannot open ISP stage CSV");
    }
    csv << "device,sequence,index,buffer_timestamp_ns,raw_queued_ns,raw_dequeued_ns,"
           "readback_kick_ns,mi_complete_ns,tasklet_queued_ns,tasklet_run_ns,done_ns,ioctl_dq_ns\n";
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        const auto& frame = frames[i];
        const auto candidate =
            outputs.find({frame.sequence, frame.buffer.index, frame.buffer.timestamp});
        if (candidate == outputs.end() || !frame.done)
        {
            continue;
        }
        if (candidate->second.size() != 1)
        {
            throw std::runtime_error("Ambiguous ISP output stream or repeated completion");
        }
        const auto& key = candidate->second.front();
        const auto& chain = stages.at(key);
        std::vector<Time> times{frame.buffer.timestamp};
        for (const auto& name : order)
        {
            const auto entry = chain.find(name);
            if (entry == chain.end())
            {
                break;
            }
            if (entry->second.size() != 1)
            {
                throw std::runtime_error("Repeated ISP stage: multi-pass capture is not supported");
            }
            times.push_back(entry->second.front()->time);
        }
        if (times.size() != order.size() + 1)
        {
            continue;
        }
        times.push_back(*frame.done);
        times.push_back(frame.ioctl_dequeue);
        if (!std::is_sorted(times.begin(), times.end()))
        {
            throw std::runtime_error("ISP stage order or timestamp origin is invalid");
        }
        complete[i] = true;
        csv << std::get<0>(key) << ',' << frame.sequence << ',' << frame.buffer.index;
        for (const auto time : times)
        {
            csv << ',' << time;
        }
        csv << '\n';
        for (std::size_t step = 0; step < metrics.size(); ++step)
        {
            samples[step].push_back((times[step + 1] - times[step]) / 1e6);
        }
    }
    const auto first = std::find(complete.begin(), complete.end(), true);
    const auto last = std::find(complete.rbegin(), complete.rend(), true);
    if (first == complete.end())
    {
        throw std::runtime_error("No complete ISP chain matches the target V4L2 frames");
    }
    if (std::find(first, last.base(), false) != last.base())
    {
        throw std::runtime_error("ISP stage missing inside capture, not a window boundary");
    }
    const auto paired = samples.front().size();
    std::cout << ",\"isp_stages\":{\"available\":true,\"events\":" << event_count
              << ",\"complete_frames\":" << paired
              << ",\"boundary_incomplete_frames\":" << frames.size() - paired;
    for (std::size_t step = 0; step < metrics.size(); ++step)
    {
        distribution(metrics[step].c_str(), samples[step]);
    }
    std::cout << '}';
}

// Context is evidence, not an attribution of a particular IRQ to a particular frame.
void report_gap_windows(const std::vector<Event>& events, const std::vector<Frame>& frames)
{
    std::vector<double> periods;
    for (std::size_t i = 1; i < frames.size(); ++i)
    {
        const auto& previous = frames[i - 1];
        const auto& current = frames[i];
        const auto step = static_cast<std::uint32_t>(current.sequence - previous.sequence);
        if (current.buffer.timestamp > previous.buffer.timestamp)
            periods.push_back(double(current.buffer.timestamp - previous.buffer.timestamp) / step);
    }
    std::sort(periods.begin(), periods.end());
    std::cout << ",\"gap_diagnostics\":{\"period_source\":\"median timestamp interval per sequence step\""
              << ",\"window_limit\":64,\"estimated_period_ms\":";
    const auto period = periods.empty() ? 0.0 : periods[periods.size() / 2];
    if (period > 0)
        std::cout << period / 1e6;
    else
        std::cout << "null";
    std::cout << ",\"windows\":[";
    std::size_t anomalies = 0;
    for (std::size_t i = 1; i < frames.size(); ++i)
    {
        const auto& previous = frames[i - 1];
        const auto& current = frames[i];
        const auto step = static_cast<std::uint32_t>(current.sequence - previous.sequence);
        const auto dq_interval = current.ioctl_dequeue - previous.ioctl_dequeue;
        if (step == 1 && (period <= 0 || dq_interval <= period * 2.5))
            continue;
        if (++anomalies > 64)
            continue;
        if (anomalies > 1)
            std::cout << ',';
        const auto since = previous.done.value_or(previous.core_dequeue);
        const auto until = current.done.value_or(current.core_dequeue);
        unsigned held = 0;
        // Only leases observed inside this trace; boundary leases remain unknown.
        for (std::size_t j = 0; j < i; ++j)
            if (frames[j].ioctl_dequeue <= until
                && (!frames[j].returned || *frames[j].returned > until))
                ++held;
        const char* observation = step > 1 ? "sequence_gap_at_dequeue" : "long_dequeue_interval";
        if (step == 1 && current.done && current.ioctl_dequeue - *current.done > period * 2.5)
            observation = "completion_to_dequeue_delay";
        std::cout << "{\"previous_sequence\":" << previous.sequence
                  << ",\"sequence\":" << current.sequence << ",\"missing\":" << step - 1
                  << ",\"observation\":\"" << observation << "\""
                  << ",\"ioctl_dq_ns\":" << current.ioctl_dequeue
                  << ",\"ioctl_interval_ms\":" << dq_interval / 1e6
                  << ",\"timestamp_interval_ms\":";
        if (current.buffer.timestamp >= previous.buffer.timestamp)
            std::cout << (current.buffer.timestamp - previous.buffer.timestamp) / 1e6;
        else
            std::cout << "null";
        std::cout << ",\"completion_interval_ms\":";
        if (previous.done && current.done && *current.done >= *previous.done)
            std::cout << (*current.done - *previous.done) / 1e6;
        else
            std::cout << "null";
        std::cout << ",\"done_to_ioctl_ms\":";
        if (current.done)
            std::cout << (current.ioctl_dequeue - *current.done) / 1e6;
        else
            std::cout << "null";
        std::cout << ",\"observed_held_at_completion_lower_bound\":" << held
                  << ",\"irq_window_begin_ns\":" << since
                  << ",\"irq_window_end_ns\":" << until << ",\"irq_entries\":[";
        std::map<unsigned, unsigned> counts;
        for (const auto& event : events)
            if (event.name == "irq_handler_entry" && event.time > since && event.time <= until)
                ++counts[static_cast<unsigned>(number(event, "irq"))];
        bool comma = false;
        for (const auto& [irq, count] : counts)
        {
            if (comma)
                std::cout << ',';
            comma = true;
            std::cout << "{\"irq\":" << irq << ",\"count\":" << count << '}';
        }
        std::cout << "]}";
    }
    std::cout << "],\"anomalies\":" << anomalies
              << ",\"truncated\":" << (anomalies > 64 ? anomalies - 64 : 0) << '}';
}

void analyze(const std::vector<Event>& events,
             unsigned minor,
             unsigned cpus,
             const std::string& csv_path)
{
    std::map<BufferKey, Time> completions;
    std::map<DequeueKey, std::vector<std::pair<Buffer, Time>>> dequeues;
    for (const auto& event : events)
    {
        if (event.name != "vb2_buf_done" && event.name != "vb2_dqbuf")
        {
            continue;
        }
        Buffer buffer{field(event, "owner"),
                      static_cast<unsigned>(number(event, "index")),
                      number(event, "timestamp")};
        if (event.name == "vb2_buf_done")
        {
            if (!completions
                     .emplace(BufferKey{buffer.owner, buffer.index, buffer.timestamp}, event.time)
                     .second)
            {
                throw std::runtime_error("Duplicate buffer completion identity");
            }
        }
        else
        {
            // V4L2 timeval truncates the core's nanosecond buffer timestamp to microseconds.
            dequeues[{event.pid, buffer.index, buffer.timestamp / 1000}].push_back(
                {buffer, event.time});
        }
    }

    std::vector<Frame> frames;
    std::map<unsigned, std::size_t> outstanding;
    std::set<int> capture_pids;
    std::set<std::string> owners;
    unsigned leading_without_core = 0, without_done = 0, unpaired_returns = 0;
    std::uint64_t sequence_gaps = 0;
    for (const auto& event : events)
    {
        if ((event.name != "v4l2_dqbuf" && event.name != "v4l2_qbuf")
            || number(event, "minor") != minor)
        {
            continue;
        }
        const auto index = static_cast<unsigned>(number(event, "index"));
        if (event.name == "v4l2_qbuf")
        {
            const auto previous = outstanding.find(index);
            if (previous == outstanding.end())
            {
                ++unpaired_returns;
                continue;
            }
            frames[previous->second].returned = event.time;
            outstanding.erase(previous);
            continue;
        }
        if (event.fields.find("TIMESTAMP_MONOTONIC") == std::string::npos)
        {
            throw std::runtime_error("Target buffer timestamp is not CLOCK_MONOTONIC");
        }
        const auto found = dequeues.find({event.pid, index, number(event, "timestamp") / 1000});
        if (found == dequeues.end())
        {
            if (!frames.empty())
            {
                throw std::runtime_error("Core dequeue missing inside capture");
            }
            ++leading_without_core;
            continue;
        }
        if (found->second.size() != 1)
        {
            throw std::runtime_error("Ambiguous queue identity; refusing timestamp-only pairing");
        }
        const auto& [buffer, core_time] = found->second.front();
        const auto done = completions.find({buffer.owner, index, buffer.timestamp});
        std::optional<Time> done_time;
        if (done != completions.end())
        {
            done_time = done->second;
        }
        else
        {
            if (!frames.empty() && without_done < frames.size())
            {
                throw std::runtime_error("Completion missing inside capture");
            }
            ++without_done;
        }
        if (core_time > event.time || (done_time && *done_time > core_time)
            || buffer.timestamp > event.time || outstanding.count(index))
        {
            throw std::runtime_error("Invalid buffer order or buffer reused without QBUF");
        }
        const auto sequence = static_cast<unsigned>(number(event, "sequence"));
        if (!frames.empty())
        {
            const auto step = static_cast<std::uint32_t>(sequence - frames.back().sequence);
            if (!step || step > 1000000)
            {
                throw std::runtime_error("Duplicate sequence or stream reset inside capture");
            }
            sequence_gaps += step - 1;
        }
        outstanding[index] = frames.size();
        frames.push_back({sequence, buffer, event.pid, done_time, core_time, event.time, {}});
        capture_pids.insert(event.pid);
        owners.insert(buffer.owner);
    }
    if (frames.empty() || owners.size() != 1)
    {
        throw std::runtime_error("No target frames or queue owner changed inside capture");
    }

    std::vector<double> done_to_dq, return_hold, timestamp_age, wake_delay, intervals;
    std::map<int, Time> pending_wakes;
    std::map<unsigned, unsigned> capture_runs;
    for (const auto& event : events)
    {
        if (event.name == "sched_wakeup")
        {
            const auto pid = static_cast<int>(number(event, "pid"));
            if (capture_pids.count(pid))
            {
                pending_wakes.emplace(pid, event.time);
            }
        }
        else if (event.name == "sched_switch")
        {
            const auto pid = static_cast<int>(number(event, "next_pid"));
            if (capture_pids.count(pid))
            {
                ++capture_runs[event.cpu];
            }
            const auto wake = pending_wakes.find(pid);
            if (wake != pending_wakes.end())
            {
                wake_delay.push_back((event.time - wake->second) / 1e6);
                pending_wakes.erase(wake);
            }
        }
    }
    std::ofstream csv(csv_path);
    if (!csv)
    {
        throw std::runtime_error("Cannot open frame CSV");
    }
    csv << "sequence,index,buffer_timestamp_ns,done_ns,core_dq_ns,ioctl_dq_ns,return_ns\n";
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        const auto& frame = frames[i];
        csv << frame.sequence << ',' << frame.buffer.index << ',' << frame.buffer.timestamp << ',';
        if (frame.done)
        {
            csv << *frame.done;
            done_to_dq.push_back((frame.ioctl_dequeue - *frame.done) / 1e6);
        }
        csv << ',' << frame.core_dequeue << ',' << frame.ioctl_dequeue << ',';
        if (frame.returned)
        {
            csv << *frame.returned;
            return_hold.push_back((*frame.returned - frame.ioctl_dequeue) / 1e6);
        }
        csv << '\n';
        timestamp_age.push_back((frame.ioctl_dequeue - frame.buffer.timestamp) / 1e6);
        if (i)
        {
            intervals.push_back((frame.ioctl_dequeue - frames[i - 1].ioctl_dequeue) / 1e6);
        }
    }
    std::cout
        << std::fixed << std::setprecision(6)
        << "{\"scope\":\"kernel completion and ioctl tracepoints; not exposure or display latency\""
        << ",\"minor\":" << minor << ",\"frames\":" << frames.size()
        << ",\"loss_stats_cpus\":" << cpus << ",\"trace_overruns\":0"
        << ",\"queue_owner\":\"" << *owners.begin() << "\""
        << ",\"leading_without_core\":" << leading_without_core
        << ",\"leading_without_done\":" << without_done
        << ",\"unpaired_qbuf_boundary\":" << unpaired_returns
        << ",\"trailing_without_qbuf\":" << outstanding.size()
        << ",\"sequence_gaps\":" << sequence_gaps;
    distribution("done_to_ioctl_dq", done_to_dq);
    distribution("dq_to_qbuf_hold", return_hold);
    distribution("buffer_timestamp_to_ioctl_dq", timestamp_age);
    distribution("capture_wakeup_to_run", wake_delay);
    distribution("ioctl_dq_interval", intervals);
    std::cout << ",\"capture_runs_by_cpu\":[";
    bool comma = false;
    for (const auto& [cpu, runs] : capture_runs)
    {
        if (comma)
        {
            std::cout << ',';
        }
        comma = true;
        std::cout << "{\"cpu\":" << cpu << ",\"switch_ins\":" << runs << '}';
    }
    std::cout << ']';
    report_gap_windows(events, frames);
    report_irqs(events);
    report_isp_stages(events, frames, csv_path);
    std::cout << "}\n";
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc != 5)
        {
            throw std::runtime_error(
                "Usage: kernel_video_trace_probe TRACE STATS VIDEO_MINOR FRAMES.csv");
        }
        const auto cpus = verify_stats(argv[2]);
        analyze(read_events(argv[1]), static_cast<unsigned>(std::stoul(argv[3])), cpus, argv[4]);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
