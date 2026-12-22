#pragma once

#include "event_journal.hpp"
#include <QObject>
#include <QJsonObject>
#include <QVariantList>

namespace rkrobot
{
class QtEventLog final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QVariantList events READ events NOTIFY changed)

  public:
    explicit QtEventLog(QObject* parent = nullptr);
    void configure(QString path);
    void append(QString kind, qulonglong entry, QString detail = {}, QString artifact = {});
    void poll();
    void close();
    QString detail() const;
    QVariantList events() const;
    QJsonObject report() const;

  signals:
    void changed();

  private:
    std::unique_ptr<EventJournal> journal_;
    JournalSnapshot state_;
};
} // namespace rkrobot
