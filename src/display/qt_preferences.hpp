#pragma once

#include "roi_monitor.hpp"
#include <QObject>
#include <QJsonObject>
#include <QVariantMap>
#include <future>

namespace rkrobot
{
struct UserPreferences
{
    QString source{"test"}, input_url, publish_url;
    QString camera_profile{"1080p"};
    int bitrate{2500000}, gop{30}, rotation{};
    bool mirrored{};
    RoiRegion roi;
};

struct PreferenceLoad
{
    UserPreferences values;
    QString status{"Missing"};
    int schema{};
    QString stored_camera_profile; // Preserve disk value across command-line overrides.
};

bool validate_preferences(const UserPreferences& values);
PreferenceLoad load_preferences(const QString& path);
QString write_preferences(const QString& path, const UserPreferences& values);

// GUI-thread adapter; explicit saves use a single background writer.
class QtPreferences final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QVariantMap values READ values NOTIFY changed)

  public:
    explicit QtPreferences(QObject* parent = nullptr);
    ~QtPreferences() override;
    void configure(QString path, const PreferenceLoad& initial, bool enabled);
    bool save(UserPreferences values);
    void reject_input();
    void poll();
    void close();
    bool enabled() const;
    bool busy() const;
    QString detail() const;
    QVariantMap values() const;
    QJsonObject report() const;

  signals:
    void changed();

  private:
    QString path_, status_{"Disabled"};
    UserPreferences values_, pending_;
    std::future<QString> saving_;
    bool enabled_{};
    unsigned saved_{}, errors_{};
    int committed_schema_{};
};
} // namespace rkrobot
