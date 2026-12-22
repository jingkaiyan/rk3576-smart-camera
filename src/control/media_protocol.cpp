#include "shared_audio_source.hpp"
#include "media_protocol.hpp"
#include <json-c/json.h>
#include <cctype>
#include <memory>
#include <set>
#include <stdexcept>

namespace rkrobot::ipc
{
namespace
{
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

Json adopt_json(json_object* o)
{
    return Json(o, json_object_put);
}

void require(bool b)
{
    if (!b)
    {
        throw std::invalid_argument("InvalidArgument");
    }
}

json_object* require_field(json_object* o, const char* key, json_type type)
{
    json_object* v = nullptr;
    require(json_object_object_get_ex(o, key, &v) && v && json_object_get_type(v) == type);
    return v;
}

void validate_keys(json_object* o, std::initializer_list<const char*> allowed)
{
    std::set<std::string> names;
    for (auto* s : allowed)
    {
        names.emplace(s);
    }
    json_object_object_foreach(o, key, value)
    {
        (void)value;
        require(names.count(key) != 0);
    }
}

std::string read_string(json_object* o, const char* key, std::size_t limit)
{
    auto* v = require_field(o, key, json_type_string);
    std::string s(json_object_get_string(v),
                  static_cast<std::size_t>(json_object_get_string_len(v)));
    require(!s.empty() && s.size() <= limit && s.find('\0') == std::string::npos);
    return s;
}

bool valid_identifier(const std::string& s)
{
    for (unsigned char c : s)
    {
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
        {
            return false;
        }
    }
    return true;
}

std::uint64_t read_unsigned(json_object* o, const char* key, std::uint64_t low, std::uint64_t high)
{
    auto* v = require_field(o, key, json_type_int);
    const auto signed_value = json_object_get_int64(v);
    require(signed_value >= 0);
    const auto n = json_object_get_uint64(v);
    require(n >= low && n <= high);
    return n;
}

// json-c replaces duplicate object keys. Inspect the already-valid JSON text first
// so escaped duplicate keys are rejected too, instead of silently choosing one.
struct UniqueKeys
{
    const std::string& text;
    std::size_t position{0};

    void skip_whitespace()
    {
        while (position < text.size() && std::isspace(static_cast<unsigned char>(text[position])))
        {
            ++position;
        }
    }

    std::string read_quoted_string(bool decode_key)
    {
        const auto start = position++;
        while (position < text.size())
        {
            if (text[position] == '\\')
            {
                position += 2;
                continue;
            }
            if (text[position++] == '"')
            {
                break;
            }
        }
        if (!decode_key)
        {
            return {};
        }

        const auto token = text.substr(start, position - start);
        auto value = adopt_json(json_tokener_parse(token.c_str()));
        require(value && json_object_get_type(value.get()) == json_type_string);
        std::string decoded(json_object_get_string(value.get()),
                            static_cast<std::size_t>(json_object_get_string_len(value.get())));
        require(decoded.find('\0') == std::string::npos);
        return decoded;
    }

    void read_object()
    {
        ++position;
        skip_whitespace();
        std::set<std::string> seen;
        if (text[position] == '}')
        {
            ++position;
            return;
        }
        for (;;)
        {
            skip_whitespace();
            require(text[position] == '"');
            require(seen.insert(read_quoted_string(true)).second);
            skip_whitespace();
            require(text[position++] == ':');
            value();
            skip_whitespace();
            if (text[position++] == '}')
            {
                return;
            }
        }
    }

    void read_array()
    {
        ++position;
        skip_whitespace();
        if (text[position] == ']')
        {
            ++position;
            return;
        }
        for (;;)
        {
            value();
            skip_whitespace();
            if (text[position++] == ']')
            {
                return;
            }
        }
    }

    // 输入已由 json-c 严格校验；这里只检查每个对象是否存在重复键。
    void value()
    {
        skip_whitespace();
        require(position < text.size());
        if (text[position] == '{')
        {
            read_object();
            return;
        }
        if (text[position] == '[')
        {
            read_array();
            return;
        }
        if (text[position] == '"')
        {
            read_quoted_string(false);
            return;
        }
        while (position < text.size() && text[position] != ',' && text[position] != '}'
               && text[position] != ']'
               && !std::isspace(static_cast<unsigned char>(text[position])))
        {
            ++position;
        }
    }
};

void put(json_object* o, const char* key, const std::string& v)
{
    json_object_object_add(
        o, key, json_object_new_string_len(v.data(), static_cast<int>(v.size())));
}

void putn(json_object* o, const char* key, std::uint64_t n)
{
    json_object_object_add(o, key, json_object_new_uint64(n));
}

std::string encode(json_object* o)
{
    return json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
}

const char* error_name(Error e)
{
    switch (e)
    {
    case Error::None:
        return "None";
    case Error::InvalidArgument:
        return "InvalidArgument";
    case Error::Conflict:
        return "Conflict";
    case Error::Busy:
        return "Busy";
    case Error::StaleRevision:
        return "StaleRevision";
    case Error::Deadline:
        return "Deadline";
    case Error::Backend:
        return "Backend";
    case Error::LeaseExpired:
        return "LeaseExpired";
    case Error::Interrupted:
        return "Interrupted";
    case Error::NotFound:
        return "NotFound";
    case Error::AlreadyFinal:
        return "AlreadyFinal";
    case Error::StaleLease:
        return "StaleLease";
    }
    return "Backend";
}

// 语法、命令参数和响应字段各自处理，避免一个函数承担所有协议细节。
Json parse_json_document(const std::string& text)
{
    require(!text.empty() && text.size() <= max_payload && text.find('\0') == std::string::npos);
    auto* tok = json_tokener_new_ex(16);
    if (!tok)
    {
        throw std::bad_alloc();
    }
    json_tokener_set_flags(tok, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
    auto root = adopt_json(json_tokener_parse_ex(tok, text.data(), static_cast<int>(text.size())));
    const auto error = json_tokener_get_error(tok);
    auto end = json_tokener_get_parse_end(tok);
    json_tokener_free(tok);
    while (end < text.size() && std::isspace(static_cast<unsigned char>(text[end])))
    {
        ++end;
    }
    require(error == json_tokener_success && root && end == text.size()
            && json_object_get_type(root.get()) == json_type_object);
    UniqueKeys{text}.value();
    return root;
}

void decode_start_arguments(json_object* object, Command& command, const std::string& type)
{
    command.kind = type == "start" ? Kind::Start : Kind::Configure;
    validate_keys(object,
                  {"schema_version",
                   "request_id",
                   "caller_instance_id",
                   "command_type",
                   "ttl_ms",
                   "lease_ms",
                   "arguments",
                   "expected_configuration_revision"});
    command.ttl_ms = static_cast<unsigned>(read_unsigned(object, "ttl_ms", 0, 30000));
    json_object* lease = nullptr;
    if (json_object_object_get_ex(object, "lease_ms", &lease))
    {
        require(type == "start");
        command.lease_ms = static_cast<unsigned>(read_unsigned(object, "lease_ms", 100, 5000));
        require(command.ttl_ms == 0 || command.lease_ms <= command.ttl_ms);
    }
    auto* arguments = require_field(object, "arguments", json_type_object);
    json_object* duration = nullptr;
    json_object* action = nullptr;
    if (json_object_object_get_ex(arguments, "action", &action))
    {
        require(type == "start");
        validate_keys(arguments, {"action", "configuration_token"});
        const auto kind = read_string(arguments, "action", 16);
        require(kind == "snapshot" || kind == "recording" || kind == "publishing");
        command.task_kind = kind == "snapshot"    ? TaskKind::Snapshot
                            : kind == "recording" ? TaskKind::Recording
                                                  : TaskKind::Publishing;
        command.configuration_token = read_string(arguments, "configuration_token", 64);
        require(command.configuration_token.size() == 64);
    }
    else if (json_object_object_get_ex(arguments, "duration_ms", &duration))
    {
        validate_keys(arguments, {"duration_ms"});
        command.spec.duration_ms =
            static_cast<unsigned>(read_unsigned(arguments, "duration_ms", 500, 20000));
    }
    else
    {
        validate_keys(arguments, {"video_buffers", "audio_buffers"});
        command.spec = {static_cast<unsigned>(read_unsigned(arguments, "video_buffers", 1, 1800)),
                        static_cast<unsigned>(read_unsigned(arguments, "audio_buffers", 1, 3000))};
    }
    require(command.ttl_ms != 0 || command.task_kind != TaskKind::Media);
    json_object* revision = nullptr;
    if (command.kind == Kind::Configure)
    {
        command.revision = read_unsigned(object, "expected_configuration_revision", 0, INT64_MAX);
    }
    else
    {
        require(!json_object_object_get_ex(object, "expected_configuration_revision", &revision));
    }
}

void decode_task_arguments(json_object* object, Command& command, const std::string& type)
{
    if (type == "get")
    {
        command.kind = Kind::Get;
    }
    else if (type == "stop")
    {
        command.kind = Kind::Stop;
    }
    else if (type == "cancel")
    {
        command.kind = Kind::Cancel;
    }
    else if (type == "renew")
    {
        command.kind = Kind::Renew;
    }
    else
    {
        command.kind = Kind::Preview;
    }
    if (command.kind == Kind::Preview)
    {
        validate_keys(object,
                      {"schema_version",
                       "request_id",
                       "caller_instance_id",
                       "command_type",
                       "task_id",
                       "runtime_epoch",
                       "arguments"});
        auto* arguments = require_field(object, "arguments", json_type_object);
        validate_keys(arguments, {"enabled"});
        command.enabled =
            json_object_get_boolean(require_field(arguments, "enabled", json_type_boolean));
    }
    else if (command.kind == Kind::Renew)
    {
        validate_keys(object,
                      {"schema_version",
                       "request_id",
                       "caller_instance_id",
                       "command_type",
                       "task_id",
                       "runtime_epoch",
                       "lease_sequence"});
        command.lease_sequence = read_unsigned(object, "lease_sequence", 1, INT64_MAX);
    }
    else
    {
        validate_keys(object,
                      {"schema_version",
                       "request_id",
                       "caller_instance_id",
                       "command_type",
                       "task_id",
                       "runtime_epoch"});
    }
    command.task_id = read_unsigned(object, "task_id", 1, INT64_MAX);
    command.runtime_epoch = read_string(object, "runtime_epoch", 36);
    require(command.runtime_epoch.size() == 36 && valid_identifier(command.runtime_epoch));
}


void append_speech_snapshot(json_object* object, const SpeechSnapshot& snapshot)
{
    auto speech = adopt_json(json_object_new_object());
    json_object_object_add(speech.get(), "enabled", json_object_new_boolean(snapshot.enabled));
    json_object_object_add(speech.get(), "active", json_object_new_boolean(snapshot.active));
    json_object_object_add(speech.get(), "eos", json_object_new_boolean(snapshot.eos));
    json_object_object_add(
        speech.get(), "clip_ready", json_object_new_boolean(snapshot.clip_ready));
    putn(speech.get(), "samples", snapshot.samples);
    putn(speech.get(), "frames", snapshot.frames);
    putn(speech.get(), "voice_frames", snapshot.voice_frames);
    putn(speech.get(), "starts", snapshot.starts);
    putn(speech.get(), "clips", snapshot.clips);
    putn(speech.get(), "dropped_clips", snapshot.dropped_clips);
    putn(speech.get(), "discontinuities", snapshot.discontinuities);
    putn(speech.get(), "errors", snapshot.errors);
    putn(speech.get(), "last_start_sample", snapshot.last_start_sample);
    putn(speech.get(), "last_end_sample", snapshot.last_end_sample);
    putn(speech.get(), "last_clip_samples", snapshot.last_clip_samples);
    json_object_object_add(object, "speech", speech.release());
}

void append_recording_snapshot(json_object* object, const RecordingSnapshot& snapshot)
{
    auto recording = adopt_json(json_object_new_object());
    append_speech_snapshot(recording.get(), snapshot.speech);
    put(recording.get(), "phase", snapshot.phase);
    put(recording.get(), "clock", snapshot.clock);
    put(recording.get(), "artifact", snapshot.artifact);
    put(recording.get(), "detail", snapshot.detail);
    putn(recording.get(), "video_buffers", snapshot.video_buffers);
    putn(recording.get(), "audio_buffers", snapshot.audio_buffers);
    putn(recording.get(), "encoded_video_buffers", snapshot.encoded_video_buffers);
    putn(recording.get(), "encoded_audio_buffers", snapshot.encoded_audio_buffers);
    putn(recording.get(), "preview_buffers", snapshot.preview_buffers);
    putn(recording.get(), "preview_changes", snapshot.preview_changes);
    putn(recording.get(), "timestamp_errors", snapshot.timestamp_errors);
    json_object_object_add(
        recording.get(), "preview_attached", json_object_new_boolean(snapshot.preview_attached));
    json_object_object_add(
        recording.get(), "preview_pending", json_object_new_boolean(snapshot.preview_pending));
    json_object_object_add(object, "recording", recording.release());
}

void append_diagnostic(json_object* object, const char* key, const MediaDiagnostic& diagnostic)
{
    auto value = adopt_json(json_object_new_object());
    put(value.get(), "factory", diagnostic.factory);
    put(value.get(), "domain", diagnostic.domain);
    json_object_object_add(value.get(), "code", json_object_new_int(diagnostic.code));
    json_object_object_add(object, key, value.release());
}

void append_stream_snapshot(json_object* object, const StreamSnapshot& snapshot)
{
    auto stream = adopt_json(json_object_new_object());
    append_speech_snapshot(stream.get(), snapshot.speech);
    put(stream.get(), "phase", snapshot.phase);
    put(stream.get(), "detail", snapshot.detail);
    put(stream.get(), "video_caps", snapshot.video_caps);
    put(stream.get(), "audio_caps", snapshot.audio_caps);
    put(stream.get(), "remote_presentation", "unknown");
    put(stream.get(), "clock", snapshot.clock);
    json_object_object_add(
        stream.get(), "local_playback", json_object_new_boolean(snapshot.local_playback));
    putn(stream.get(), "video_buffers", snapshot.video_buffers);
    putn(stream.get(), "audio_buffers", snapshot.audio_buffers);
    putn(stream.get(), "transport_buffers", snapshot.transport_buffers);
    putn(stream.get(), "timestamp_errors", snapshot.timestamp_errors);
    putn(stream.get(), "warnings", snapshot.warnings);
    append_diagnostic(stream.get(), "last_error", snapshot.last_error);
    append_diagnostic(stream.get(), "last_warning", snapshot.last_warning);
    json_object_object_add(object, "streaming", stream.release());
}

void append_task_response(json_object* object,
                          const Task& task,
                          IRecordingControl* recording,
                          IStreamControl* streaming)
{
    putn(object, "task_id", task.operation.task);
    put(object, "task_kind", name(task.request.kind));
    put(object, "configuration_token", task.request.configuration_token);
    put(object, "task_epoch", task.operation.epoch);
    putn(object, "generation", task.operation.generation);
    putn(object, "lease_ms", task.request.lease_ms);
    putn(object, "lease_sequence", task.lease_sequence);
    const auto now = Clock::now();
    const bool leased = task.lease_deadline && *task.lease_deadline > now && !terminal(task.state)
                        && task.state != State::Cancelling;
    json_object_object_add(object, "lease_active", json_object_new_boolean(leased));
    const auto remaining =
        leased && *task.lease_deadline > now
            ? std::chrono::duration_cast<std::chrono::milliseconds>(*task.lease_deadline - now)
                  .count()
            : 0;
    putn(object, "lease_remaining_ms", static_cast<std::uint64_t>(remaining));
    put(object, "state", name(task.state));
    put(object, "task_error", error_name(task.error));
    put(object, "detail", task.detail);
    if (!task.artifact.empty())
    {
        put(object, "artifact", task.artifact);
    }
    if (recording)
    {
        const auto s = recording->snapshot();
        if (s.operation == task.operation)
        {
            append_recording_snapshot(object, s);
        }
    }
    if (streaming)
    {
        const auto snapshot = streaming->snapshot();
        if (snapshot.operation == task.operation)
        {
            append_stream_snapshot(object, snapshot);
        }
    }
}

} // namespace

Command decode(const std::string& text)
{
    auto root = parse_json_document(text);
    auto* object = root.get();
    (void)read_unsigned(object, "schema_version", 1, 1);
    Command command{};
    command.request_id = read_string(object, "request_id", 64);
    command.caller_instance =
        read_string(object, "caller_instance_id", 48); // Leaves room for trusted UID prefix.
    require(valid_identifier(command.request_id) && valid_identifier(command.caller_instance));
    const auto type = read_string(object, "command_type", 16);
    if (type == "status")
    {
        command.kind = Kind::Status;
        validate_keys(object,
                      {"schema_version", "request_id", "caller_instance_id", "command_type"});
    }
    else if (type == "start" || type == "configure")
    {
        decode_start_arguments(object, command, type);
    }
    else if (type == "get" || type == "cancel" || type == "preview" || type == "stop"
             || type == "renew")
    {
        decode_task_arguments(object, command, type);
    }
    else
    {
        throw std::invalid_argument("InvalidArgument");
    }
    return command;
}

std::string rejection(const std::string& id, const std::string& code)
{
    auto o = adopt_json(json_object_new_object());
    putn(o.get(), "schema_version", 1);
    put(o.get(), "request_id", id);
    json_object_object_add(o.get(), "ok", json_object_new_boolean(false));
    put(o.get(), "error", code);
    return encode(o.get());
}

std::string dispatch(Controller& controller,
                     const Command& command,
                     unsigned uid,
                     Clock::time_point received,
                     IRecordingControl* recording,
                     IStreamControl* streaming,
                     SharedAudioSource* audio)
{
    const auto caller = std::to_string(uid) + ":" + command.caller_instance;
    auto response = adopt_json(json_object_new_object());
    auto* object = response.get();
    putn(object, "schema_version", 1);
    put(object, "request_id", command.request_id);
    put(object, "runtime_epoch", controller.epoch());
    json_object_object_add(object, "ok", json_object_new_boolean(true));
    if (audio)
    {
        auto voice = adopt_json(json_object_new_object());
        putn(voice.get(), "samples", audio->speech().samples);
        putn(voice.get(), "errors", audio->speech().errors);
        json_object_object_add(object, "voice", voice.release());
    }
    if (command.kind == Kind::Start)
    {
        const auto receipt = controller.submit({caller,
                                                command.request_id,
                                                command.ttl_ms,
                                                command.spec,
                                                command.lease_ms,
                                                command.task_kind,
                                                command.configuration_token},
                                               received);
        if (receipt.error != Error::None)
        {
            return rejection(command.request_id, error_name(receipt.error));
        }
        controller.tick(Clock::now()); // Queue delay counts against the original TTL.
        append_task_response(object, *controller.get(receipt.task), nullptr, nullptr);
        json_object_object_add(object, "replay", json_object_new_boolean(receipt.replay));
    }
    else if (command.kind == Kind::Get || command.kind == Kind::Cancel
             || command.kind == Kind::Preview || command.kind == Kind::Stop
             || command.kind == Kind::Renew)
    {
        if (command.kind != Kind::Get && command.runtime_epoch != controller.epoch())
        {
            return rejection(command.request_id, "StaleEpoch");
        }
        const auto* task = controller.get(command.task_id);
        if (!task || task->request.caller != caller)
        {
            return rejection(command.request_id, "NotFound");
        }
        if (task->operation.epoch != command.runtime_epoch)
        {
            return rejection(command.request_id, "StaleEpoch");
        }
        if (command.kind == Kind::Renew)
        {
            const auto renewed =
                controller.renew(command.task_id, caller, command.lease_sequence, Clock::now());
            if (renewed.error != Error::None)
            {
                return rejection(command.request_id, error_name(renewed.error));
            }
            json_object_object_add(object, "replay", json_object_new_boolean(renewed.replay));
        }
        if (command.kind == Kind::Cancel && recording)
        {
            auto snapshot = recording->snapshot();
            if (snapshot.operation == task->operation && snapshot.commit_decided)
            {
                return rejection(command.request_id, "AlreadyFinal");
            }
        }
        if (command.kind == Kind::Cancel && !controller.cancel(command.task_id, caller))
        {
            return rejection(command.request_id, "AlreadyFinal");
        }
        if (command.kind == Kind::Stop)
        {
            if (!recording)
            {
                return rejection(command.request_id, "CapabilityUnavailable");
            }
            if (terminal(task->state))
            {
                return rejection(command.request_id, "AlreadyFinal");
            }
            if (!recording->stop(task->operation))
            {
                return rejection(command.request_id, "Busy");
            }
            put(object, "stop_status", "Accepted");
        }
        if (command.kind == Kind::Preview)
        {
            if (!recording)
            {
                return rejection(command.request_id, "CapabilityUnavailable");
            }
            if (terminal(task->state))
            {
                return rejection(command.request_id, "AlreadyFinal");
            }
            if (!recording->preview(task->operation, command.enabled))
            {
                return rejection(command.request_id, "Busy");
            }
        }
        append_task_response(object, *task, recording, streaming);
    }
    else if (command.kind == Kind::Configure)
    {
        if (Clock::now() >= received + std::chrono::milliseconds(command.ttl_ms))
        {
            return rejection(command.request_id, "Deadline");
        }
        const auto result = controller.configure(command.revision, command.spec);
        if (result != Error::None)
        {
            return rejection(command.request_id, error_name(result));
        }
        putn(object, "configuration_revision", controller.configuration_revision());
    }
    else
    {
        putn(object, "configuration_revision", controller.configuration_revision());
        const auto spec = controller.configuration();
        putn(object, "video_buffers", spec.video_buffers);
        putn(object, "audio_buffers", spec.audio_buffers);
        putn(object, "duration_ms", spec.duration_ms);
        if (streaming)
        {
            put(object, "backend", streaming->backend_name());
        }
        else
        {
            put(object, "backend", recording ? recording->backend_name() : "host_synthetic_only");
        }
    }
    return encode(object);
}
} // namespace rkrobot::ipc
