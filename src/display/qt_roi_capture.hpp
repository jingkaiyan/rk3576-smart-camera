#pragma once

#include "roi_monitor.hpp"
#include "roi_capture_policy.hpp"
#include <QObject>
#include <QJsonObject>
#include <functional>
#include <memory>

namespace rkrobot
{
class QtSnapshotController;
class SharedVideoSource;

// GUI-thread adapter. Uses the existing snapshot owner and source subscription.
class QtRoiCapture final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)

  public:
    using Source = std::function<std::shared_ptr<SharedVideoSource>()>;
    QtRoiCapture(QtSnapshotController& snapshot, Source source, QObject* parent = nullptr);
    void arm(bool enabled, std::uint64_t entries);
    void update(const RoiSnapshot& roi, bool ready, bool busy, std::uint64_t now_ms);
    void settle();
    bool enabled() const;
    QString detail() const;
    QJsonObject report() const;

  signals:
    void changed();
    void eventRecorded(QString kind, qulonglong entry, QString detail, QString artifact);

  private:
    QtSnapshotController& snapshot_;
    Source source_;
    RoiCapturePolicy policy_;
    std::uint64_t pending_entry_{};
};
} // namespace rkrobot
