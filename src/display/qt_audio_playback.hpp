#pragma once
#include <QObject>
#include <QJsonObject>
#include <memory>

namespace rkrobot
{
class SharedVideoSource;

// Plays decoded network PCM only; never owns a transport or capture device.
class QtAudioPlayback final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
  public:
    explicit QtAudioPlayback(QObject* parent = nullptr);
    ~QtAudioPlayback() override;
    void start(std::shared_ptr<SharedVideoSource> source);
    void stop();
    void poll();
    bool active() const;
    QString detail() const;
    QJsonObject report() const;
  signals:
    void changed();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
