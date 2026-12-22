#include "recording_catalog.hpp"
#include "recording_catalog_store.hpp"
#include "recording_read.hpp"
#include <condition_variable>
#include <future>
#include <deque>
#include <mutex>
#include <thread>

namespace rkrobot
{
namespace
{
enum class CommandKind
{
    Refresh,
    Index,
    Next,
    Previous,
    First,
    Open,
    Remove,
    Maintain
};

struct Command
{
    CommandKind kind{CommandKind::Refresh};
    std::string artifact;
    std::shared_ptr<RecordingOpenRequest> request{};
    std::shared_ptr<std::promise<RecordingRetentionResult>> maintenance{};
    RecordingRetentionPolicy retention{};
    bool reserve_next{false};
};
} // namespace

struct RecordingCatalog::Impl
{
    std::string directory;
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::deque<Command> queue;
    RecordingCatalogSnapshot state;
    bool closing{false}, available{true};
    std::thread worker;

    explicit Impl(std::string path)
        : directory(std::move(path)),
          worker(
              [this]
              {
                  run();
              })
    {
    }

    void publish(RecordingCatalogSnapshot observed)
    {
        std::lock_guard<std::mutex> lock(mutex);
        observed.pending = state.pending;
        observed.errors = state.errors;
        observed.dropped = state.dropped;
        observed.revision = state.revision + 1;
        observed.last_indexed_artifact = state.last_indexed_artifact;
        observed.delete_phase = state.delete_phase;
        observed.delete_artifact = state.delete_artifact;
        observed.delete_reason = state.delete_reason;
        observed.deleted = state.deleted + observed.recovered_delete_artifacts.size();
        observed.recovered_deletions =
            state.recovered_deletions + observed.recovered_delete_artifacts.size();
        for (const auto& name : observed.recovered_delete_artifacts)
        {
            if (name == observed.delete_artifact)
            {
                observed.delete_phase = "Completed";
                observed.delete_reason.clear();
            }
        }
        state = std::move(observed);
    }

    void failed(const char* detail)
    {
        std::lock_guard<std::mutex> lock(mutex);
        state.phase = "Error";
        state.error = detail;
        state.recent.clear(); // Do not expose a previously checked view after failure.
        state.next_page_after.clear();
        ++state.errors;
        ++state.revision;
    }

    std::vector<std::string> page_request(CommandKind kind, const std::vector<std::string>& current)
    {
        auto pages = current;
        switch (kind)
        {
        case CommandKind::Next:
        {
            std::lock_guard<std::mutex> lock(mutex);
            pages.push_back(state.next_page_after);
            break;
        }
        case CommandKind::Previous:
            pages.pop_back();
            break;
        case CommandKind::First:
            pages.resize(1);
            break;
        case CommandKind::Refresh:
        case CommandKind::Index:
        case CommandKind::Open:
        case CommandKind::Remove:
        case CommandKind::Maintain:
            break;
        }
        return pages;
    }

    void run()
    {
        try
        {
            detail::CatalogStore store(directory);
            std::vector<std::string> pages{std::string{}}; // Worker-owned page anchors.
            publish(store.reconcile());
            for (;;)
            {
                Command command;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    wake.wait(lock,
                              [&]
                              {
                                  return closing || !queue.empty();
                              });
                    if (queue.empty() && closing)
                    {
                        break;
                    }
                    command = std::move(queue.front());
                    queue.pop_front();
                }
                try
                {
                    bool removed = false;
                    if (command.kind == CommandKind::Index)
                    {
                        store.index(command.artifact);
                    }
                    if (command.kind == CommandKind::Remove)
                    {
                        const auto result = store.erase(command.artifact);
                        removed = result.phase == "Completed";
                        std::lock_guard<std::mutex> lock(mutex);
                        state.delete_phase = result.phase;
                        state.delete_reason = result.reason;
                        state.deleted += removed ? 1 : 0;
                    }
                    if (command.kind == CommandKind::Open && !command.request->cancelled())
                    {
                        try
                        {
                            command.request->complete({store.open(command.artifact), {}});
                        }
                        catch (const std::exception& error)
                        {
                            command.request->complete({{}, error.what()});
                        }
                    }
                    if (command.kind == CommandKind::Maintain)
                    {
                        auto result = store.maintain(
                            command.retention, command.reserve_next, command.artifact);
                        removed = !result.removed.empty();
                        command.maintenance->set_value(std::move(result));
                    }
                    auto next_pages = page_request(command.kind, pages);
                    if (removed)
                    {
                        next_pages.resize(1);
                    }
                    auto observed = store.reconcile(next_pages.back());
                    if (observed.page_reset)
                    {
                        next_pages.resize(1);
                    }
                    observed.page_number = static_cast<unsigned>(next_pages.size());
                    // A failed query must not advance the navigation history.
                    pages = std::move(next_pages);
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (command.kind == CommandKind::Index)
                        {
                            state.last_indexed_artifact = command.artifact;
                        }
                    }
                    publish(std::move(observed));
                }
                catch (const std::exception& error)
                {
                    if (command.kind == CommandKind::Remove)
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        if (state.delete_phase == "Deleting")
                        {
                            state.delete_phase = "Rejected";
                            state.delete_reason = "catalog_failure";
                        }
                    }
                    if (command.maintenance)
                    {
                        try
                        {
                            command.maintenance->set_value({false, error.what(), {}});
                        }
                        catch (const std::future_error&)
                        {
                        }
                    }
                    failed(error.what());
                }
                std::lock_guard<std::mutex> lock(mutex);
                --state.pending;
                ++state.revision;
            }
        }
        catch (const std::exception& error)
        {
            failed(error.what());
            std::lock_guard<std::mutex> lock(mutex);
            available = false;
            state.worker_available = false;
            ++state.revision;
            state.dropped += queue.size();
            state.pending = 0;
            for (auto& command : queue)
            {
                if (command.maintenance)
                {
                    command.maintenance->set_value({false, error.what(), {}});
                }
                if (command.request)
                {
                    command.request->complete({{}, error.what()});
                }
            }
            queue.clear();
        }
    }

    bool enqueue(Command command)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const bool navigation = command.kind == CommandKind::Next
                                || command.kind == CommandKind::Previous
                                || command.kind == CommandKind::First;
        // Single-flight navigation prevents repeated clicks from walking pages
        // against an obsolete view. Busy/no-next is a no-op, not dropped work.
        if ((navigation || command.kind == CommandKind::Remove)
            && (state.pending || state.phase == "Starting"))
        {
            return false;
        }
        if (command.kind == CommandKind::Remove && state.phase != "Ready")
        {
            return false;
        }
        if (command.kind == CommandKind::Next
            && (state.phase != "Ready" || state.next_page_after.empty()
                || state.page_number >= RecordingCatalog::entry_limit))
        {
            return false;
        }
        if ((command.kind == CommandKind::Previous || command.kind == CommandKind::First)
            && state.page_number <= 1)
        {
            return false;
        }
        if (closing || !available || queue.size() >= RecordingCatalog::queue_limit)
        {
            ++state.dropped;
            ++state.revision;
            return false;
        }
        queue.push_back(std::move(command));
        if (queue.back().kind == CommandKind::Remove)
        {
            state.delete_phase = "Deleting";
            state.delete_artifact = queue.back().artifact;
            state.delete_reason.clear();
        }
        ++state.pending;
        ++state.revision;
        wake.notify_one();
        return true;
    }
};

RecordingCatalog::RecordingCatalog(std::string directory)
    : impl_(std::make_unique<Impl>(std::move(directory)))
{
}

RecordingCatalog::~RecordingCatalog()
{
    close();
}

bool RecordingCatalog::index_committed(std::string name)
{
    if (!detail::valid_artifact_name(name))
    {
        return false;
    }
    return impl_->enqueue({CommandKind::Index, std::move(name)});
}

bool RecordingCatalog::refresh()
{
    return impl_->enqueue({});
}

bool RecordingCatalog::next_page()
{
    return impl_->enqueue({CommandKind::Next, {}});
}

bool RecordingCatalog::previous_page()
{
    return impl_->enqueue({CommandKind::Previous, {}});
}

bool RecordingCatalog::first_page()
{
    return impl_->enqueue({CommandKind::First, {}});
}

std::shared_ptr<RecordingOpenRequest> RecordingCatalog::open_committed(std::string name)
{
    if (!detail::valid_artifact_name(name))
    {
        return {};
    }
    auto request = std::make_shared<RecordingOpenRequest>();
    if (!impl_->enqueue({CommandKind::Open, std::move(name), request}))
    {
        return {};
    }
    return request;
}

bool RecordingCatalog::remove_committed(std::string name)
{
    return detail::valid_artifact_name(name)
           && impl_->enqueue({CommandKind::Remove, std::move(name)});
}

RecordingRetentionResult RecordingCatalog::maintain(const RecordingRetentionPolicy& policy,
                                                    bool reserve_next,
                                                    std::string committed)
{
    validate_recording_retention(policy);
    auto result = std::make_shared<std::promise<RecordingRetentionResult>>();
    auto future = result->get_future();
    Command command;
    command.kind = CommandKind::Maintain;
    command.artifact = std::move(committed);
    command.maintenance = result;
    command.retention = policy;
    command.reserve_next = reserve_next;
    if (!impl_->enqueue(std::move(command)))
    {
        return {false, "retention_catalog_busy", {}};
    }
    return future.get();
}

RecordingCatalogSnapshot RecordingCatalog::snapshot() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->state;
}

void RecordingCatalog::close()
{
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->closing = true;
        impl_->wake.notify_one();
    }
    if (impl_->worker.joinable())
    {
        impl_->worker.join();
    }
}
} // namespace rkrobot
