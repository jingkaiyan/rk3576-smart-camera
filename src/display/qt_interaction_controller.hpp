#pragma once
#include <QObject>
#include <QJsonObject>
#include <memory>

namespace rkrobot
{
class QtVideoSession;

class QtInteractionController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
  public:
    explicit QtInteractionController(QtVideoSession&, QObject* parent = nullptr);
    ~QtInteractionController() override;
    Q_INVOKABLE QString request(QString command, QString origin = "ui", QString request_id = {});
    Q_INVOKABLE QString requestPublishing(QString endpoint, int bitrate, int gop, bool microphone);
    QString detail() const;
    QJsonObject report() const;
  signals:
    void changed();

  private:
    QString finish(QString status, QString detail);
    bool media_busy() const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    QtVideoSession& session_;
};
} // namespace rkrobot
