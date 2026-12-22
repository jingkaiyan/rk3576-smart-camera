#pragma once
#include <QJsonObject>
#include <QString>
#include <memory>

namespace rkrobot
{
// Caller must quiesce every other commit on this CRTC until capture returns.
// Uses a private out-fence; never reads Qt's DRM event queue.
class DrmWriteback final
{
  public:
    DrmWriteback(int borrowed_fd, unsigned crtc, QString directory);
    ~DrmWriteback();
    void capture();
    void publish();
    QJsonObject report() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
