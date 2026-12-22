#pragma once
#include <memory>
class QQuickWindow;

namespace rkrobot
{
class QtRemoteInput final
{
  public:
    explicit QtRemoteInput(QQuickWindow* window);
    ~QtRemoteInput();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
