#pragma once
#include <QByteArray>
#include <QRect>
#include <QSize>
#include <memory>
#include <functional>
#include <QSurfaceFormat>
#include <gst/gst.h>

namespace rkrobot
{
// Copy the Qt UI on the render thread; compose/read remote pixels on a shared
// worker GL context. The bounded job owns its camera lease through completion.
class QtAtomicMirror
{
  public:
    explicit QtAtomicMirror(QSurfaceFormat format = {});
    ~QtAtomicMirror();
    std::function<QByteArray()> prepare(GstBuffer*, QSize output, QRect video);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
