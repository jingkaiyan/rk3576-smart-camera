#pragma once

#include "media_control.hpp"
#include "resource_governor.hpp"
#include <functional>
#include <QJsonObject>
#include <QString>
#include <memory>

namespace rkrobot
{
class QtVideoSession;

// One GUI-thread Controller owns all media job receipts, including DDS requests.
// The existing Qt media controllers remain backend/presentation adapters.
class QtTaskService
{
  public:
    explicit QtTaskService(QtVideoSession&);
    ~QtTaskService();
    using ResourceReader = std::function<ResourceSample()>;
    void enable_frequency_guard();
    void configure_resource_reader(ResourceReader);
    void configure_journal(QString path);
    void configure_dds(QString key, QString address, QString peer, QString service);
    QString submit(TaskKind, QJsonObject parameters = {}, QString request_id = {});
    QString stop(TaskKind);
    void poll();
    void settle();
    void request_shutdown();
    QJsonObject report() const;
    std::string dispatch(const std::string& body, const std::string& expected_epoch = {});

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
