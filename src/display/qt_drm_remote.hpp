#pragma once
#include <QJsonObject>
#include <memory>
#include <gst/gst.h>
class QQuickWindow;

namespace rkrobot
{
// Remote access captures the final display, independently of camera lifetime.
class QtDrmRemote final
{
  public:
    QtDrmRemote();
    ~QtDrmRemote();
    void attach(QQuickWindow* window);
    void suspend();
    void set_video_sink(GstElement* sink);
    void shutdown();
    QJsonObject report() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
