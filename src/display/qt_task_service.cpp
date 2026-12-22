#include "thread_policy.hpp"
#include "qt_task_service.hpp"
#include "frequency_lease_client.hpp"
#include "media_protocol.hpp"
#include "qt_input_controller.hpp"
#include "qt_interaction_controller.hpp"
#include "qt_publish_controller.hpp"
#include "qt_recording_controller.hpp"
#include "qt_snapshot_controller.hpp"
#include "qt_video_session.hpp"
#include "task_store.hpp"
#include "shared_video_encoder.hpp"
#include "shared_video_source.hpp"
#if RKROBOT_DDS_CONTROL
#include "dds_control_server.hpp"
#endif

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <QUuid>
#include <QTimer>
#include <map>
#include <future>
#include <sys/stat.h>
#include <cerrno>
#include <unistd.h>

namespace rkrobot
{
struct QtTaskService::Impl
{
    struct Configuration
    {
        QJsonObject parameters;
    };

    struct Running
    {
        Operation operation;
        QString observed_phase;
        bool cancel_requested{false};
    };

    QtVideoSession& session;
    std::map<TaskKind, Configuration> configurations;
    std::map<TaskKind, Running> running;
    std::map<TaskKind, std::uint64_t> latest;

    struct Reading
    {
        ResourceSample sample;
        ResourceClock::time_point captured;
    };

    std::shared_ptr<LinuxResourceSampler> sampler{std::make_shared<LinuxResourceSampler>()};
    ResourceReader resource_reader{[sensor = sampler]
                                   {
                                       return sensor->read();
                                   }};
    std::future<Reading> pending_reading;
    ResourceClock::time_point next_reading{};
    ResourceGovernor governor;
    FrequencyLeaseClient frequency;
    unsigned counter_notify_ms{500};
    bool faulted{false};
    bool dispatching{false};
    bool journal_enabled{false};
    bool shutting_down{false};

    QObject* backend(TaskKind kind) const
    {
        if (kind == TaskKind::Snapshot)
        {
            return session.snapshot();
        }
        return kind == TaskKind::Recording ? session.recording() : session.publisher();
    }

    QString token(TaskKind kind) const
    {
        const auto& config = configurations.at(kind);
        QJsonObject identity{{"kind", name(kind)},
                             {"parameters", config.parameters},
                             {"descriptor_version", 1},
                             {"source", session.source()},
                             {"profile", session.camera_profile_name()},
                             {"source_generation", qint64(session.source_generation())}};
        if (session.source() == "network")
        {
            identity.insert("network_endpoint", session.network_endpoint());
        }
        if (kind == TaskKind::Snapshot)
        {
            identity.insert(
                "directory",
                qobject_cast<QtSnapshotController*>(session.snapshot())->task_directory());
        }
        if (kind == TaskKind::Recording)
        {
            const auto* recorder = qobject_cast<QtRecordingController*>(session.recording());
            identity.insert("recording", recorder->task_configuration());
            if (session.source() == "camera" && session.camera_profile_name() == "1080p60")
            {
                auto encoder = recorder->shared_video_encoder();
                if (!encoder)
                {
                    encoder = qobject_cast<QtPublishController*>(session.publisher())
                                  ->shared_video_encoder();
                }
                identity.insert("encoder_bitrate",
                                int(encoder ? encoder->bitrate()
                                            : camera_profile("1080p60").recording_bitrate_bps));
                identity.insert("encoder_gop", int(encoder ? encoder->gop() : 30));
            }
        }
        return QString::fromLatin1(
            QCryptographicHash::hash(QJsonDocument(identity).toJson(QJsonDocument::Compact),
                                     QCryptographicHash::Sha256)
                .toHex());
    }

    ResourceDecision resource_decision() const
    {
        return governor.decision(ResourceClock::now(),
                                 {session.phase() == "Playing",
                                  session.recording()->property("active").toBool() || session.event_recording_enabled(),
                                  session.publisher()->property("active").toBool()});
    }

    void poll_resources()
    {
        const auto now = ResourceClock::now();
        if (pending_reading.valid()
            && pending_reading.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
        {
            const auto reading = pending_reading.get();
            governor.observe(reading.sample, reading.captured);
        }
        if (!pending_reading.valid() && now >= next_reading)
        {
            next_reading = now + std::chrono::seconds(1);
            try
            {
                pending_reading = std::async(std::launch::async,
                                             [reader = resource_reader]
                                             {
                                                 threads::apply(threads::Role::Monitor);
                                                 Reading reading{{}, ResourceClock::now()};
                                                 try
                                                 {
                                                     reading.sample = reader();
                                                 }
                                                 catch (const std::exception&)
                                                 {
                                                     // An unreadable sensor is never interpreted as
                                                     // a healthy zero.
                                                 }
                                                 return reading;
                                             });
            }
            catch (const std::exception&)
            {
                // Existing samples will expire; the GUI remains responsive.
            }
        }
        const auto decision = resource_decision();
        if (shutting_down)
        {
            frequency.disconnect();
        }
        else
        {
            frequency.update(decision.admit_new
                                     && decision.mode == ResourceMode::Telepresence,
                             now);
        }
        if (decision.counter_notify_ms != counter_notify_ms)
        {
            counter_notify_ms = decision.counter_notify_ms;
            session.apply_resource_limits(counter_notify_ms);
        }
    }

    QJsonObject resource_report() const
    {
        const auto decision = resource_decision();
        const auto age = governor.sample_age_ms(ResourceClock::now());
        const auto& sample = governor.sample();
        return {
            {"pressure", name(decision.pressure)},
            {"mode", name(decision.mode)},
            {"reason", decision.reason},
            {"admit_new", decision.admit_new},
            {"frequency_lease",
             QJsonObject{{"enabled", frequency.enabled()},
                         {"connected", frequency.connected()},
                         {"state", QString::fromStdString(frequency.state())}}},
            {"counter_notify_ms", int(decision.counter_notify_ms)},
            {"sample_age_ms", age ? QJsonValue(qint64(*age)) : QJsonValue()},
            {"available_mib",
             age ? QJsonValue(qint64(sample.available_bytes / 1048576)) : QJsonValue()},
            {"cpu_percent", sample.cpu_percent ? QJsonValue(*sample.cpu_percent) : QJsonValue()},
            {"temperature_mc",
             sample.temperature_millicelsius ? QJsonValue(*sample.temperature_millicelsius)
                                             : QJsonValue()}};
    }

    bool admission_available() const
    {
        return !faulted && !shutting_down && resource_decision().admit_new
               && session.phase() == "Playing" && !session.input()->property("busy").toBool();
    }

    struct Port final : IMediaPort
    {
        Impl& owner;

        explicit Port(Impl& value)
            : owner(value)
        {
        }

        bool supports_spec(const Spec&) const override
        {
            return false;
        }

        bool start(const Operation&, const Spec&) override
        {
            return false;
        }

        bool supports_request(const Request& request) const override
        {
            const auto found = owner.configurations.find(request.kind);
            return found != owner.configurations.end()
                   && request.configuration_token == owner.token(request.kind).toStdString()
                   && (request.kind != TaskKind::Publishing
                       || !found->second.parameters.value("endpoint").toString().isEmpty());
        }

        Error admission_error(const Request&) const override
        {
            return owner.admission_available() ? Error::None : Error::Busy;
        }

        bool allows_parallel(const Request& first, const Request& second) const override
        {
            return first.kind != second.kind && first.kind != TaskKind::Media
                   && second.kind != TaskKind::Media
                   && (first.kind == TaskKind::Snapshot || second.kind == TaskKind::Snapshot
                       || owner.session.concurrent_encoding_allowed());
        }

        bool start_request(const Operation& operation, const Request& request) override
        {
            if (!supports_request(request) || !owner.admission_available()
                || owner.backend(request.kind)->property("active").toBool())
            {
                return false;
            }
            const auto kind = request.kind;
            if (kind == TaskKind::Snapshot)
            {
                owner.session.begin_snapshot_task();
            }
            else if (kind == TaskKind::Recording)
            {
                owner.session.begin_recording_task();
            }
            else
            {
                const auto parameters = owner.configurations.at(kind).parameters;
                owner.session.begin_publishing_task(parameters.value("endpoint").toString(),
                                                    parameters.value("bitrate").toInt(),
                                                    parameters.value("gop").toInt(),
                                                    parameters.value("microphone").toBool());
            }
            if (!owner.backend(kind)->property("active").toBool())
            {
                return false;
            }
            owner.running.emplace(kind, Running{operation, {}});
            owner.latest[kind] = operation.task;
            return true;
        }

        void cancel(const Operation& operation) override
        {
            for (auto& entry : owner.running)
            {
                if (!(entry.second.operation == operation))
                {
                    continue;
                }
                entry.second.cancel_requested = true;
                if (entry.first == TaskKind::Snapshot)
                {
                    qobject_cast<QtSnapshotController*>(owner.session.snapshot())->shutdown();
                }
                else if (entry.first == TaskKind::Recording)
                {
                    qobject_cast<QtRecordingController*>(owner.session.recording())->stop();
                }
                else
                {
                    qobject_cast<QtPublishController*>(owner.session.publisher())->stop();
                }
                return;
            }
        }

        std::vector<Event> poll() override
        {
            std::vector<Event> events;
            for (auto item = owner.running.begin(); item != owner.running.end();)
            {
                auto& running = item->second;
                auto* backend = owner.backend(item->first);
                if (running.cancel_requested && item->first == TaskKind::Recording)
                {
                    // Recording may still be preparing when cancellation arrives.
                    // Latch the request until the recorder can start EOS finalization.
                    qobject_cast<QtRecordingController*>(backend)->stop();
                }
                const auto phase = backend->property("phase").toString();
                if (backend->property("active").toBool())
                {
                    if (phase != running.observed_phase)
                    {
                        if (phase == "Capturing" || phase == "Recording" || phase == "Publishing")
                        {
                            events.push_back({running.operation, EventKind::Started, {}});
                        }
                        else if (phase == "Finalizing")
                        {
                            events.push_back({running.operation, EventKind::Finalizing, {}});
                        }
                        running.observed_phase = phase;
                    }
                    ++item;
                    continue;
                }
                const bool settled =
                    item->first == TaskKind::Snapshot
                    || (item->first == TaskKind::Recording
                            ? qobject_cast<QtRecordingController*>(backend)->task_settled()
                            : qobject_cast<QtPublishController*>(backend)->task_settled());
                if (!settled)
                {
                    ++item;
                    continue;
                }
                const auto artifact = backend->property("artifact").toString().toStdString();
                const bool committed = phase == "Completed" && !artifact.empty();
                const auto kind = committed ? EventKind::Completed
                                  : phase == "Stopped" || phase == "Cancelled" ? EventKind::Stopped
                                                                               : EventKind::Failed;
                events.push_back(
                    {running.operation,
                     kind,
                     std::string("Qt ") + name(item->first) + " backend: " + phase.toStdString(),
                     committed,
                     artifact});
                item = owner.running.erase(item);
            }
            return events;
        }
    } port;

    std::unique_ptr<SqliteTaskStore> store;
    std::unique_ptr<Controller> controller;
#if RKROBOT_DDS_CONTROL
    std::unique_ptr<ddscontrol::Server> dds;
#endif

    QTimer timer;

    explicit Impl(QtVideoSession& value)
        : session(value),
          port(*this)
    {
        configurations.emplace(TaskKind::Snapshot, Configuration{});
        configurations.emplace(TaskKind::Recording, Configuration{});
        configurations.emplace(TaskKind::Publishing, Configuration{});
        controller = std::make_unique<Controller>(port);
    }

    void collect()
    {
        for (const auto& event : port.poll())
        {
            controller->on_event(event);
        }
    }

    void fail_closed()
    {
        faulted = true;
        // Cleanup remains available even when no further journal writes can succeed.
        qobject_cast<QtSnapshotController*>(session.snapshot())->shutdown();
        qobject_cast<QtPublishController*>(session.publisher())->shutdown();
        qobject_cast<QtRecordingController*>(session.recording())->shutdown();
        QCoreApplication::exit(1);
    }
};

QtTaskService::QtTaskService(QtVideoSession& session)
    : impl_(std::make_unique<Impl>(session))
{
    impl_->timer.setInterval(50);
    QObject::connect(&impl_->timer,
                     &QTimer::timeout,
                     &impl_->timer,
                     [this]
                     {
                         poll();
                     });
    impl_->timer.start();
}

QtTaskService::~QtTaskService() = default;

void QtTaskService::enable_frequency_guard()
{
    impl_->frequency.enable();
}

void QtTaskService::configure_resource_reader(ResourceReader reader)
{
    if (!reader || impl_->pending_reading.valid() || !impl_->latest.empty())
    {
        throw std::logic_error("Resource reader must be configured before sampling or admission");
    }
    impl_->resource_reader = std::move(reader);
}

void QtTaskService::configure_journal(QString path)
{
    if (!impl_->latest.empty() || impl_->journal_enabled)
    {
        throw std::logic_error("Task journal must be configured before admission");
    }
    const auto parent = QFileInfo(path).absolutePath();
    const auto bytes = parent.toLocal8Bit();

    struct stat directory
    {
    };

    if (!QDir::isAbsolutePath(path) || (::mkdir(bytes.constData(), 0700) != 0 && errno != EEXIST)
        || ::lstat(bytes.constData(), &directory) != 0 || !S_ISDIR(directory.st_mode)
        || directory.st_uid != geteuid() || (directory.st_mode & 0077) != 0)
    {
        throw TaskStoreError("Private Qt task journal directory unavailable");
    }
    auto store = std::make_unique<SqliteTaskStore>(path.toStdString());
    auto controller = std::make_unique<Controller>(impl_->port, 64, store.get());
    impl_->controller = std::move(controller);
    impl_->store = std::move(store);
    impl_->journal_enabled = true;
}

void QtTaskService::configure_dds(QString key, QString address, QString peer, QString service)
{
#if RKROBOT_DDS_CONTROL
    if (impl_->dds || !impl_->journal_enabled)
    {
        throw std::logic_error("DDS requires a configured persistent GUI task owner");
    }
    ddscontrol::Options options;
    options.key_file = key.toStdString();
    options.address = address.toStdString();
    options.peer = peer.toStdString();
    options.service = service.toStdString();
    impl_->dds = std::make_unique<ddscontrol::Server>(options);
#else
    Q_UNUSED(key);
    Q_UNUSED(address);
    Q_UNUSED(peer);
    Q_UNUSED(service);
    throw std::logic_error("Qt DDS control was not compiled");
#endif
}

QString QtTaskService::submit(TaskKind kind, QJsonObject parameters, QString request_id)
{
    if (impl_->dispatching || impl_->faulted)
    {
        return "Busy";
    }
    QScopedValueRollback<bool> guard(impl_->dispatching, true);
    try
    {
        impl_->collect();
        const auto caller = std::to_string(geteuid()) + ":qt";
        const bool known =
            !request_id.isEmpty() && impl_->controller->find(caller, request_id.toStdString());
        if (!known && !impl_->admission_available())
        {
            return "Busy";
        }
        if (impl_->running.count(kind) && !known)
        {
            return request_id.isEmpty() ? "AlreadyActive" : "Busy";
        }
        impl_->configurations.at(kind).parameters = std::move(parameters);
        if (request_id.isEmpty())
        {
            request_id = QUuid::createUuid().toString(QUuid::Id128);
        }
        Request request{caller,
                        request_id.toStdString(),
                        kind == TaskKind::Snapshot ? 5000u : 0u,
                        {},
                        0,
                        kind,
                        impl_->token(kind).toStdString()};
        const auto receipt = impl_->controller->submit(request, Clock::now());
        if (receipt.error != Error::None)
        {
            if (receipt.error == Error::Conflict)
            {
                return "Conflict";
            }
            return receipt.error == Error::Busy ? "Busy" : "Unavailable";
        }
        impl_->latest[kind] = receipt.task;
        impl_->controller->tick(Clock::now());
        return impl_->controller->get(receipt.task)->state == State::Failed ? "Unavailable"
                                                                            : "Accepted";
    }
    catch (const TaskStoreError&)
    {
        impl_->fail_closed();
        return "Unavailable";
    }
}

QString QtTaskService::stop(TaskKind kind)
{
    if (impl_->faulted || impl_->dispatching)
    {
        return "Busy";
    }
    QScopedValueRollback<bool> guard(impl_->dispatching, true);
    try
    {
        impl_->collect();
        const auto item = impl_->running.find(kind);
        if (item == impl_->running.end())
        {
            return "AlreadyActive";
        }
        const auto* task = impl_->controller->get(item->second.operation.task);
        return impl_->controller->cancel(task->operation.task, task->request.caller)
                   ? "Accepted"
                   : "AlreadyActive";
    }
    catch (const TaskStoreError&)
    {
        impl_->fail_closed();
        return "Unavailable";
    }
}

void QtTaskService::request_shutdown()
{
    impl_->shutting_down = true;
    impl_->frequency.disconnect();
    stop(TaskKind::Snapshot);
    stop(TaskKind::Recording);
    stop(TaskKind::Publishing);
}

std::string QtTaskService::dispatch(const std::string& body, const std::string& expected_epoch)
{
    if (impl_->faulted || impl_->dispatching)
    {
        return ipc::rejection({}, "Busy");
    }
    QScopedValueRollback<bool> guard(impl_->dispatching, true);
    try
    {
        const auto command = ipc::decode(body);
        if (command.kind != ipc::Kind::Status && expected_epoch != impl_->controller->epoch())
        {
            return ipc::rejection(command.request_id, "StaleEpoch");
        }
        impl_->collect();
        const auto encoded = ipc::dispatch(*impl_->controller, command, geteuid(), Clock::now());
        if (command.kind != ipc::Kind::Status)
        {
            return encoded;
        }
        auto status = QJsonDocument::fromJson(QByteArray::fromStdString(encoded)).object();
        status.insert("backend", "qt_media_owner");
        status.remove("video_buffers");
        status.remove("audio_buffers");
        status.remove("duration_ms");
        status.remove("configuration_revision");
        status.insert("tasks", report());
        return QJsonDocument(status).toJson(QJsonDocument::Compact).toStdString();
    }
    catch (const TaskStoreError&)
    {
        impl_->fail_closed();
        return ipc::rejection({}, "StorageUnavailable");
    }
    catch (const std::exception&)
    {
        return ipc::rejection({}, "InvalidArgument");
    }
}

void QtTaskService::poll()
{
    if (impl_->faulted || impl_->dispatching)
    {
        return;
    }
    impl_->poll_resources();
#if RKROBOT_DDS_CONTROL
    if (impl_->dds)
    {
        impl_->dds->poll(
            [this](const ddscontrol::Message& message)
            {
                return dispatch(message.body, message.expected_epoch);
            });
    }
#endif
    settle();
}

void QtTaskService::settle()
{
    if (impl_->faulted || impl_->dispatching)
    {
        return;
    }
    QScopedValueRollback<bool> guard(impl_->dispatching, true);
    try
    {
        impl_->collect();
        impl_->controller->tick(Clock::now());
    }
    catch (const TaskStoreError&)
    {
        impl_->fail_closed();
    }
}

QJsonObject QtTaskService::report() const
{
    QJsonObject tokens;
    QJsonObject tasks;
    for (const auto& configuration : impl_->configurations)
    {
        tokens.insert(name(configuration.first), impl_->token(configuration.first));
    }
    for (const auto& entry : impl_->latest)
    {
        const auto* task = impl_->controller->get(entry.second);
        tasks.insert(name(entry.first),
                     QJsonObject{{"task_id", qint64(entry.second)},
                                 {"task_epoch", QString::fromStdString(task->operation.epoch)},
                                 {"request_id", QString::fromStdString(task->request.request)},
                                 {"state", name(task->state)}});
    }
    return {{"runtime_epoch", QString::fromStdString(impl_->controller->epoch())},
            {"caller_instance_id", "qt"},
            {"journal_enabled", impl_->journal_enabled},
            {"faulted", impl_->faulted},
            {"resources", impl_->resource_report()},
            {"configuration_tokens", tokens},
            {"latest", tasks}};
}
} // namespace rkrobot
