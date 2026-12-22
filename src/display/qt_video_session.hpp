#pragma once
#include "resource_governor.hpp"
#include <functional>

#include "media_pull_graph.hpp"
#include "media_control.hpp"
#include <QObject>
#include <QRectF>
#include <QTimer>
#include <QString>
#include <QJsonObject>
#include <QVariantList>
#include <QVariantMap>
#include <memory>

class QQuickItem;
class QQuickWindow;

namespace rkrobot
{
struct PreferenceLoad;
struct EventRecordingPolicy;

// GUI-thread owner. Streaming callbacks update counters, never QML objects.
class QtVideoSession final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QRectF displayRect READ display_rect NOTIFY displayRectChanged)
    Q_PROPERTY(bool directDisplay READ direct_display NOTIFY changed)
    Q_PROPERTY(bool renderingSelectable READ rendering_selectable CONSTANT)
    Q_PROPERTY(bool concurrentEncodingAllowed READ concurrent_encoding_allowed NOTIFY changed)
    Q_PROPERTY(QString phase READ phase NOTIFY changed)
    Q_PROPERTY(QString detail READ detail NOTIFY changed)
    Q_PROPERTY(QString source READ source NOTIFY changed)
    Q_PROPERTY(QString cameraProfile READ camera_profile_name NOTIFY changed)
    Q_PROPERTY(QString captureResolution READ capture_resolution NOTIFY changed)
    Q_PROPERTY(bool cameraProfileEditable READ camera_profile_editable NOTIFY changed)
    Q_PROPERTY(QObject* input READ input CONSTANT)
    Q_PROPERTY(QObject* publisher READ publisher CONSTANT)
    Q_PROPERTY(QObject* audio READ audio CONSTANT)
    Q_PROPERTY(QObject* interaction READ interaction CONSTANT)
    Q_PROPERTY(QVariantMap roi READ roi NOTIFY changed)
    Q_PROPERTY(QObject* roiCapture READ roi_capture CONSTANT)
    Q_PROPERTY(QObject* eventLog READ event_log CONSTANT)
    Q_PROPERTY(QObject* preferences READ preferences CONSTANT)
    Q_PROPERTY(qulonglong receivedFrames READ received_frames NOTIFY changed)
    Q_PROPERTY(qulonglong renderedFrames READ rendered_frames NOTIFY changed)
    Q_PROPERTY(qulonglong droppedFrames READ dropped_frames NOTIFY changed)
    Q_PROPERTY(double videoFps READ video_fps NOTIFY changed)
    Q_PROPERTY(double videoAspect READ video_aspect NOTIFY changed)
    Q_PROPERTY(int rotation READ rotation NOTIFY changed)
    Q_PROPERTY(bool mirrored READ mirrored NOTIFY changed)
    Q_PROPERTY(bool motionDebug READ motion_debug WRITE set_motion_debug NOTIFY changed)
    Q_PROPERTY(bool independentVision READ independentVision CONSTANT)
    Q_PROPERTY(bool detecting READ detecting NOTIFY changed)
    Q_PROPERTY(QString detectionDetail READ detection_detail NOTIFY changed)
    Q_PROPERTY(QVariantList detections READ detections NOTIFY detectionOverlayChanged)
    Q_PROPERTY(QObject* recording READ recording CONSTANT)
    Q_PROPERTY(QVariantMap eventRecording READ event_recording NOTIFY changed)
    Q_PROPERTY(QObject* snapshot READ snapshot CONSTANT)

  public:
    explicit QtVideoSession(QString source, QObject* parent = nullptr);
    ~QtVideoSession() override;
    void attach(QQuickWindow* window, QQuickItem* item);
    bool direct_display() const;
    bool rendering_selectable() const;
    Q_INVOKABLE bool selectRendering(bool effects);
    QRectF display_rect() const;
    bool check_dependencies(QString& error) const;
    QJsonObject report() const;
    qulonglong source_generation() const;
    void configure_task_journal(QString path);
    void configure_task_dds(QString key, QString address, QString peer, QString service);
    QString submit_media_task(TaskKind, QJsonObject parameters = {}, QString request_id = {});
    QString stop_media_task(TaskKind);
    QJsonObject task_report() const;
    std::string task_dispatch(const std::string& body, const std::string& epoch);
    // Backend-only entry points. UI and DDS use the task service above.
    void begin_recording_task();
    void begin_snapshot_task();
    void begin_publishing_task(QString endpoint, int bitrate, int gop, bool microphone);
    void configure_recording(QString directory,
                             bool microphone,
                             std::uint64_t budget_bytes = 2ull * 1024 * 1024 * 1024);
    void configure_camera_profile(QString profile);
    QString camera_profile_name() const;
    QString capture_resolution() const;
    bool camera_profile_editable() const;
    Q_PROPERTY(QString cameraBootMode READ cameraBootMode CONSTANT)
    Q_PROPERTY(QString bootSwitchNotice READ bootSwitchNotice NOTIFY changed)
    QString cameraBootMode() const;
    QString bootSwitchNotice() const;
    Q_INVOKABLE void switchCameraBootMode();
    Q_INVOKABLE bool selectCameraProfile(QString profile);
    QObject* recording() const;
    void configure_snapshot(QString directory);
    // UI policy: SRT preserves validated PTS.
    void configure_network(QString endpoint);
    void configure_network(QString endpoint, SrtTiming timing);
    QObject* snapshot() const;
    QObject* input() const;
    QObject* publisher() const;
    QObject* audio() const;
    QObject* interaction() const;
    QVariantMap roi() const;
    QObject* roi_capture() const;
    QObject* event_log() const;
    QObject* preferences() const;
    void configure_preferences(QString path, const PreferenceLoad& initial, bool enabled);
    Q_INVOKABLE bool savePreferences(QString publish_url, int bitrate, int gop);
    void configure_event_log(QString path);
    Q_INVOKABLE bool toggleRoiCapture();
    Q_INVOKABLE bool configureRoi(double x, double y, double width, double height);
    Q_INVOKABLE void toggleRoi();
    void limit_detection(unsigned fps);
    void set_fixed_detection_rate(unsigned fps);
    Q_INVOKABLE void toggleNetworkAudio();
    Q_INVOKABLE void startPublishing(QString endpoint, int bitrate, int gop, bool microphone);
    QString network_endpoint() const;
    // Validates before stopping; rejects changes while a file is being saved.
    void configure_source(QString source, QString endpoint);
    Q_INVOKABLE void takeSnapshot();
    Q_INVOKABLE void startRecording();
    QVariantMap event_recording() const;
    bool event_recording_enabled() const;
    // C++ backend configuration/fault injection; never exposed to QML or remote requests.
    void configure_event_backend(EventRecordingPolicy, std::function<void(const char*)> hook = {});
    Q_INVOKABLE void toggleEventRecording();
    Q_INVOKABLE void refreshEventRecordings();
    Q_INVOKABLE void markEvent();
    Q_INVOKABLE void requestEventMode();
    Q_INVOKABLE void searchEventRecordings(QString kind, unsigned hours);
    Q_INVOKABLE void nextEventRecordings();
    Q_INVOKABLE bool setEventRecordingPolicy(unsigned pre, unsigned post, bool person, bool motion);
    Q_INVOKABLE void playEventRecording(QString artifact);
    Q_INVOKABLE void playRecording(QString artifact);
    bool recording_playback_active() const;
    Q_INVOKABLE void exportRecording(QString artifact, QString directory);
    bool recording_export_active() const;
    void shutdown();
    void configure_detection(QString model, QString cores = "dual", QString preprocessing = "auto");
    Q_INVOKABLE void toggleDetection();
    bool motion_debug() const;
    void set_motion_debug(bool enabled);
    bool independentVision() const;
    bool detecting() const;
    QString detection_detail() const;
    QVariantList detections() const;

    // C++ dependency injection only; no remote/QML policy or sysfs writes.
    void enable_frequency_guard();
    void configure_resource_reader(std::function<ResourceSample()> reader);
    void apply_resource_limits(unsigned counter_notify_ms);
    bool concurrent_encoding_allowed() const;
    QString phase() const;
    QString detail() const;
    QString source() const;
    qulonglong received_frames() const;
    qulonglong rendered_frames() const;
    qulonglong dropped_frames() const;
    double video_fps() const;
    double video_aspect() const;
    int rotation() const;
    bool mirrored() const;

    Q_INVOKABLE QString wiredAddress() const;
    Q_INVOKABLE void start();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void rotate();
    Q_INVOKABLE void toggleMirror();

  signals:
    void displayRectChanged();
    void detectionOverlayChanged();
    void changed();
    void failed();

  private:
    bool uses_shared_video_encoder() const;
    void poll();
    bool update_display_geometry();
    void poll_controllers();
    void update_detection();
    void update_detection_budget(bool starting_encoder = false);
    bool poll_preview_bus();
    void update_preview_progress();
    void start_preview(bool retry);
    void stop_preview(bool user_stop);
    void recover_network(QString detail);
    void set_phase(QString phase, QString detail);
    void fail(QString detail);
    void ensure_source();
    void release_source_if_idle();
    void stop_event_recording();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    QTimer timer_;
    bool motion_debug_{};
    QTimer detection_overlay_timer_;
};
} // namespace rkrobot
