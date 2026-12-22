#pragma once
#include "recording_export.hpp"
#include <QObject>
#include <QJsonObject>
#include <QTimer>
#include <memory>

namespace rkrobot
{
class QtRecordingExport final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString artifact READ artifact NOTIFY changed)
    Q_PROPERTY(QString directory READ directory NOTIFY changed)
    Q_PROPERTY(QString target READ target NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY changed)
  public:
    explicit QtRecordingExport(QString default_directory, QObject* parent = nullptr);
    ~QtRecordingExport() override;
    bool begin(QString artifact, QString directory, std::shared_ptr<RecordingOpenRequest> request);
    void reject(QString detail, QString artifact = {});
    Q_INVOKABLE void cancel();
    QString phase() const;
    QString detail() const;
    QString artifact() const;
    QString directory() const;
    QString target() const;
    bool active() const;
    double progress() const;
    QJsonObject report() const;
  signals:
    void changed();

  private:
    void poll();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    QTimer timer_;
};
} // namespace rkrobot
