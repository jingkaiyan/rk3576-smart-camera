#pragma once
#include <QObject>
#include <QJsonObject>
#include <memory>

namespace rkrobot
{
class SharedVideoSource;
class SharedVideoEncoder;
class SharedAudioSource;

class QtPublishController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool externallyManaged READ externally_managed CONSTANT)
    Q_PROPERTY(unsigned encodingBitrate READ encoding_bitrate NOTIFY changed)
    Q_PROPERTY(unsigned encodingGop READ encoding_gop NOTIFY changed)
    Q_PROPERTY(qulonglong videoBuffers READ video_buffers NOTIFY changed)
    Q_PROPERTY(qulonglong audioBuffers READ audio_buffers NOTIFY changed)
  public:
    explicit QtPublishController(QObject* parent = nullptr);
    ~QtPublishController() override;
    void start(std::shared_ptr<SharedVideoSource> source,
               QString endpoint,
               unsigned bitrate,
               unsigned gop,
               bool microphone,
               std::shared_ptr<SharedAudioSource> audio = {},
               std::shared_ptr<SharedVideoEncoder> encoder = {});
    void reject(QString detail);
    void poll();
    void shutdown();
    Q_INVOKABLE void stop();
    bool active() const;
    bool externally_managed() const;
    unsigned encoding_bitrate() const;
    unsigned encoding_gop() const;
    std::shared_ptr<SharedAudioSource> shared_audio(bool microphone) const;
    std::shared_ptr<SharedVideoEncoder> shared_video_encoder() const;
    QString phase() const;
    QString detail() const;
    qulonglong video_buffers() const;
    qulonglong audio_buffers() const;
    QJsonObject report() const;
    bool task_settled() const;
  signals:
    void changed();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
