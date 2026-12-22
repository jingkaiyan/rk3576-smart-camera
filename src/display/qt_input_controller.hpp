#pragma once
#include <QObject>
#include <QString>

namespace rkrobot
{
class QtVideoSession;

// GUI-thread transaction: validate, release old input, start, or restore once.
class QtInputController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)

  public:
    explicit QtInputController(QtVideoSession& session, QObject* parent = nullptr);
    bool busy() const;
    QString detail() const;
    QString endpoint() const;
    Q_INVOKABLE void apply(QString source, QString endpoint);

  signals:
    void changed();

  private:
    enum class Stage
    {
        Idle,
        Applying,
        Restoring
    };
    void observe();
    void restore();
    void finish(QString detail);
    QtVideoSession& session_;
    Stage stage_{Stage::Idle};
    QString detail_{QStringLiteral("选择输入后应用；网络源支持 H.265 / AAC")};
    QString previous_source_;
    QString previous_endpoint_;
    QString failure_;
    bool previous_running_{false};
    bool previous_detection_{false};
    bool restore_queued_{false};
};
} // namespace rkrobot
