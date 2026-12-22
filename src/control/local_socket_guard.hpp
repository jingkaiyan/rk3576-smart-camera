#pragma once

#include <string>
#include <sys/types.h>

namespace rkrobot
{
// Own the socket namespace before constructing workers or opening a listener.
// Only an owned, private, identity-stable, ECONNREFUSED socket may be reclaimed.
class LocalSocketGuard
{
  public:
    explicit LocalSocketGuard(std::string path);
    ~LocalSocketGuard();
    LocalSocketGuard(const LocalSocketGuard&) = delete;
    LocalSocketGuard& operator=(const LocalSocketGuard&) = delete;
    void mark_bound();

    std::string path;
    dev_t device{};
    ino_t inode{};
    bool bound{false};

  private:
    void recover_stale_socket();
    int ownership_{-1};
};
} // namespace rkrobot
