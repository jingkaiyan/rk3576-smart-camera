#pragma once
#include <QObject>
#include <QJsonObject>
#include <memory>

namespace rkrobot
{
class SharedVideoSource;

// One bounded JPEG request from the existing capture owner; no display readback.
class QtSnapshotController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString artifact READ artifact NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)

  public:
    explicit QtSnapshotController(QObject* parent = nullptr);
    ~QtSnapshotController() override;
    void configure(QString directory);
    void start(std::shared_ptr<SharedVideoSource> source);
    void poll();
    void shutdown();
    bool active() const;
    QString phase() const;
    QString artifact() const;
    QString detail() const;
    QJsonObject report() const;
    QString task_directory() const;

  signals:
    void changed();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
