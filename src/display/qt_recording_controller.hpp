#pragma once
#include <QObject>
#include <QJsonObject>
#include <QVariantList>
#include <memory>
#include <cstdint>

namespace rkrobot
{
class SharedVideoSource;
class SharedVideoEncoder;
class SharedAudioSource;
class QtRecordingPlayback;
class QtRecordingExport;

// GUI-owner adapter around the existing recorder, not another muxer/state machine.
class QtRecordingController final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool continuous READ continuous NOTIFY changed)
    Q_PROPERTY(unsigned segmentSeconds READ segment_seconds NOTIFY changed)
    Q_PROPERTY(bool retentionEnabled READ retention_enabled NOTIFY changed)
    Q_PROPERTY(unsigned retentionFiles READ retention_files NOTIFY changed)
    Q_PROPERTY(unsigned retentionDays READ retention_days NOTIFY changed)
    Q_PROPERTY(QString recordingPolicyStatus READ recording_policy_status NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString failureReason READ failure_reason NOTIFY changed)
    Q_PROPERTY(QString artifact READ artifact NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(QObject* playback READ playback CONSTANT)
    Q_PROPERTY(QObject* exporter READ exporter CONSTANT)
    Q_PROPERTY(QString deleteTarget READ delete_target NOTIFY changed)
    Q_PROPERTY(QString deleteStatus READ delete_status NOTIFY changed)
    Q_PROPERTY(QString catalogStatus READ catalog_status NOTIFY changed)
    Q_PROPERTY(bool catalogNeedsAttention READ catalog_needs_attention NOTIFY changed)
    Q_PROPERTY(QVariantList recentRecordings READ recent_recordings NOTIFY changed)
    Q_PROPERTY(unsigned catalogPage READ catalog_page NOTIFY changed)
    Q_PROPERTY(bool catalogHasNext READ catalog_has_next NOTIFY changed)
    Q_PROPERTY(bool catalogBusy READ catalog_busy NOTIFY changed)
    Q_PROPERTY(bool microphone READ microphone NOTIFY changed)
    Q_PROPERTY(bool sharedVideoEncoding READ shared_video_encoding NOTIFY changed)
    Q_PROPERTY(unsigned encodingBitrate READ encoding_bitrate NOTIFY changed)
    Q_PROPERTY(unsigned encodingGop READ encoding_gop NOTIFY changed)

  public:
    explicit QtRecordingController(bool camera, QObject* parent = nullptr);
    ~QtRecordingController() override;
    void configure(QString directory,
                   bool microphone,
                   std::uint64_t budget_bytes = 2ull * 1024 * 1024 * 1024);
    void start(std::shared_ptr<SharedVideoSource> source,
               std::shared_ptr<SharedAudioSource> audio = {},
               std::shared_ptr<SharedVideoEncoder> encoder = {});
    Q_INVOKABLE bool set_recording_policy(
        bool continuous, unsigned seconds, bool retention, unsigned files, unsigned days);
    bool continuous() const;
    unsigned segment_seconds() const;
    bool retention_enabled() const;
    unsigned retention_files() const;
    unsigned retention_days() const;
    QString recording_policy_status() const;
    void set_camera(bool camera);
    void poll();
    void reject(QString detail);
    void shutdown();
    QtRecordingPlayback* playback_controller() const;
    QObject* playback() const;
    void play(QString artifact);
    QtRecordingExport* export_controller() const;
    QObject* exporter() const;
    void export_recording(QString artifact, QString directory);
    QString delete_target() const;
    QString delete_status() const;
    Q_INVOKABLE bool request_delete(QString artifact);
    Q_INVOKABLE void cancel_delete();
    Q_INVOKABLE bool confirm_delete();
    Q_INVOKABLE void refresh_recordings();
    QVariantList recent_recordings() const;
    unsigned catalog_page() const;
    bool catalog_has_next() const;
    bool catalog_busy() const;
    Q_INVOKABLE bool next_recordings();
    Q_INVOKABLE bool previous_recordings();
    Q_INVOKABLE bool first_recordings();
    QString catalog_status() const;
    bool catalog_needs_attention() const;
    QJsonObject report() const;
    bool task_settled() const;
    QJsonObject task_configuration() const;
    std::shared_ptr<SharedVideoEncoder> shared_video_encoder() const;
    QString phase() const;
    QString detail() const;
    QString failure_reason() const;
    QString artifact() const;
    bool active() const;
    std::shared_ptr<SharedAudioSource> shared_audio(bool microphone) const;
    bool microphone() const;
    bool shared_video_encoding() const;
    unsigned encoding_bitrate() const;
    unsigned encoding_gop() const;
    Q_INVOKABLE void stop();

  signals:
    void changed();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace rkrobot
