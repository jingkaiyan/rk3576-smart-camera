#pragma once
#include <QJsonObject>
#include <QRect>
#include <memory>
#include <cstdint>
#include <gst/gst.h>
class QQuickWindow;

namespace rkrobot
{
bool unified_atomic_display();

// All KMS updates are appended to Qt's render-thread request. Qt remains
// the only commit/event owner. Buffer retirement waits on a CRTC out-fence.
class QtAtomicDisplay
{
  public:
    QtAtomicDisplay();
    ~QtAtomicDisplay();
    void configure(int fd, unsigned crtc, unsigned plane, QQuickWindow*, GstElement*);
    void rectangle(QRect);
    void stage(GstBuffer*);
    void disable();
    std::uint64_t presented_input_ns() const;
    QJsonObject report() const;
    QJsonObject mirror_report() const;

  private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
} // namespace rkrobot
