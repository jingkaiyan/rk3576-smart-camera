#pragma once

#include "media_control.hpp"
#include <memory>

namespace rkrobot
{
// Synchronous durable barriers, owned by the same thread as Controller.
// Full/locked/corrupt stores fail closed; no automatic database replacement.
class SqliteTaskStore final : public ITaskStore
{
  public:
    explicit SqliteTaskStore(const std::string& path);
    ~SqliteTaskStore();
    SqliteTaskStore(const SqliteTaskStore&) = delete;
    SqliteTaskStore& operator=(const SqliteTaskStore&) = delete;
    std::vector<Task> load(std::size_t capacity) override;
    void save(const Task& task) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
