#pragma once
#include <QJsonObject>
#include <QRectF>
#include <memory>
#include <cstdint>
#include <gst/gst.h>
class QQuickItem;
class QQuickWindow;

namespace rkrobot
{
// Borrows Qt EGLFS's DRM master. Never opens a competing display owner.
class QtDrmPreview final
{
  public:
    QtDrmPreview();
    ~QtDrmPreview();
    void configure(GstElement* sink, QQuickWindow* window, QQuickItem* viewport);
    void update_rectangle(GstElement* sink, QQuickItem* viewport);
    QRectF display_rect() const;
    void disable();
    std::uint64_t presented_input_ns() const;
    QJsonObject report() const;
    QJsonObject mirror_report() const;

  private:
    struct State;
    std::shared_ptr<State> state_;
};
} // namespace rkrobot
