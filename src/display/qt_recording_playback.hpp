#pragma once
#include "recording_read.hpp"
#include <QObject>
#include <QJsonObject>
#include <QTimer>
#include <memory>

class QQuickItem;
class QQuickWindow;

namespace rkrobot
{
// GUI owner of one read capability and one clock-paced H.265/AAC playback graph.
// It never owns the live capture source or opens an arbitrary filesystem path.
class QtRecordingPlayback final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString artifact READ artifact NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(qint64 positionMs READ position_ms NOTIFY changed)
    Q_PROPERTY(qint64 durationMs READ duration_ms NOTIFY changed)
  public:
    explicit QtRecordingPlayback(QObject* parent = nullptr);
    ~QtRecordingPlayback() override;
    void attach(QQuickWindow* window, QQuickItem* item);
    void begin(QString artifact, std::shared_ptr<RecordingOpenRequest> request, bool audio = true);
    void reject(QString detail);
    Q_INVOKABLE void stop();
    bool active() const;
    QString phase() const;
    QString detail() const;
    QString artifact() const;
    qint64 position_ms() const;
    qint64 duration_ms() const;
    QJsonObject report() const;
  signals:
    void changed();

  private:
    void poll();
    void start_graph();
    void release();
    void finish(QString phase, QString detail);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    QTimer timer_;
};
} // namespace rkrobot
