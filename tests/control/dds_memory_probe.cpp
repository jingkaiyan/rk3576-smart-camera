#include "dds_control_transport.hpp"
#include <fastdds/rtps/transport/shared_mem/SharedMemTransportDescriptor.h>
#include <fastdds/dds/core/LoanableSequence.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <atomic>
#include <new>
#include <fastdds/dds/core/status/IncompatibleQosStatus.hpp>
#include <unistd.h>
#include <fastdds/rtps/transport/TransportInterface.h>

#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/topic/TopicDataType.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.h>
#include <fastrtps/utils/IPLocator.h>
#include <arpa/inet.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace rkrobot::ddscontrol
{
namespace
{
namespace fd = eprosima::fastdds::dds;
namespace rtps = eprosima::fastrtps::rtps;
using ReturnCode = eprosima::fastrtps::types::ReturnCode_t;
std::atomic<unsigned> serialized_count{0};
constexpr std::uint32_t encoded_size = sample_size + 4;

class FrameType final : public fd::TopicDataType
{
  public:
    FrameType()
    {
        setName("rkrobot::MemoryProbe_v1");
        m_typeSize = encoded_size;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
    }

    bool serialize(void* data, rtps::SerializedPayload_t* payload) override
    {
        if (!data || !payload || payload->max_size < encoded_size)
        {
            return false;
        }
        ++serialized_count;
        payload->data[0] = 0;
        payload->data[1] = 1; // XCDR1 little endian; the IDL body is only octets.
        payload->data[2] = 0;
        payload->data[3] = 0;
        std::memcpy(payload->data + 4, static_cast<Sample*>(data)->value.data(), sample_size);
        payload->encapsulation = CDR_LE;
        payload->length = encoded_size;
        return true;
    }

    bool deserialize(rtps::SerializedPayload_t* payload, void* data) override
    {
        if (!data || !payload || payload->length != encoded_size || payload->data[0] != 0
            || payload->data[1] > 1 || payload->data[2] != 0 || payload->data[3] != 0)
        {
            return false;
        }
        std::memcpy(static_cast<Sample*>(data)->value.data(), payload->data + 4, sample_size);
        return true;
    }

    std::function<std::uint32_t()> getSerializedSizeProvider(void*) override
    {
        return []
        {
            return encoded_size;
        };
    }

    void* createData() override
    {
        return new Sample;
    }

    void deleteData(void* data) override
    {
        delete static_cast<Sample*>(data);
    }

    bool getKey(void*, rtps::InstanceHandle_t*, bool) override
    {
        return false;
    }

    bool is_plain() const override
    {
        return true;
    }

    bool is_plain(fd::DataRepresentationId_t representation) const override
    {
        return representation == fd::DataRepresentationId_t::XCDR_DATA_REPRESENTATION;
    }

    bool construct_sample(void* memory) const override
    {
        new (memory) Sample;
        return true;
    }

    bool is_bounded() const override
    {
        return true;
    }
};

} // namespace
} // namespace rkrobot::ddscontrol

using namespace rkrobot::ddscontrol;

// Appended to the probe-only fixed-octet type support by the build preparation.
namespace
{
void check(bool value, const char* expression)
{
    if (!value)
    {
        throw std::runtime_error(expression);
    }
}

#define ensure(value) check((value), #value)

void wait_file(const std::filesystem::path& path)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!std::filesystem::exists(path))
    {
        ensure(std::chrono::steady_clock::now() < end);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void mark(const std::filesystem::path& path)
{
    std::ofstream output(path);
    output << "ready\n";
    ensure(static_cast<bool>(output));
}

struct Endpoint
{
    fd::TypeSupport type{new FrameType};
    fd::DomainParticipant* participant{};
    fd::DataWriter* writer{};
    fd::DataReader* reader{};

    Endpoint(const std::string& mode, bool sending, const std::string& directory)
    {
        fd::DomainParticipantQos qos;
        auto udp = std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>();
        udp->interfaceWhiteList.push_back("127.0.0.1");
        qos.transport().use_builtin_transports = false;
        qos.transport().user_transports.push_back(udp);
        rtps::Locator_t local;
        local.kind = LOCATOR_KIND_UDPv4;
        rtps::IPLocator::setIPv4(local, "127.0.0.1");
        qos.wire_protocol().builtin.metatrafficUnicastLocatorList.push_back(local);
        qos.wire_protocol().builtin.initialPeersList.push_back(local);
        if (mode == "shm")
        {
            auto shm = std::make_shared<eprosima::fastdds::rtps::SharedMemTransportDescriptor>();
            std::unique_ptr<eprosima::fastdds::rtps::TransportInterface> factory(
                shm->create_transport());
            rtps::LocatorList_t locators;
            factory->getDefaultUnicastLocators(locators, 26000 + getpid() % 10000);
            ensure(!locators.empty());
            local = *locators.begin();
            ensure(local.kind == LOCATOR_KIND_SHM);
            qos.transport().user_transports.push_back(shm);
        }
        qos.wire_protocol().default_unicast_locator_list.push_back(local);
        participant = fd::DomainParticipantFactory::get_instance()->create_participant(74, qos);
        ensure(participant && type.register_type(participant) == ReturnCode::RETCODE_OK);
        auto* topic = participant->create_topic(
            "rkrobot/memory-probe/v1", type.get_type_name(), fd::TOPIC_QOS_DEFAULT);
        ensure(topic);
        fd::DataWriterQos w;
        fd::DataReaderQos r;
        configure(w);
        configure(r);
        w.history().depth = 8;
        if (mode == "best" || mode == "mismatch")
        {
            w.reliability().kind = fd::BEST_EFFORT_RELIABILITY_QOS;
        }
        if (mode == "best")
        {
            r.reliability().kind = fd::BEST_EFFORT_RELIABILITY_QOS;
        }
        if (mode == "sharing" || mode == "loan")
        {
            w.data_sharing().on(directory);
            r.data_sharing().on(directory);
        }
        else
        {
            w.data_sharing().off();
            r.data_sharing().off();
        }
        if (sending)
        {
            auto* publisher = participant->create_publisher(fd::PUBLISHER_QOS_DEFAULT);
            ensure(publisher);
            writer = publisher->create_datawriter(topic, w);
            ensure(writer);
        }
        else
        {
            auto* subscriber = participant->create_subscriber(fd::SUBSCRIBER_QOS_DEFAULT);
            ensure(subscriber);
            reader = subscriber->create_datareader(topic, r);
            ensure(reader);
        }
    }

    template <class Qos> static void configure(Qos& qos)
    {
        qos.reliability().kind = fd::RELIABLE_RELIABILITY_QOS;
        qos.reliability().max_blocking_time = {0, 5000000};
        qos.history().kind = fd::KEEP_LAST_HISTORY_QOS;
        qos.history().depth = 4;
        qos.resource_limits().max_samples = 16;
        qos.resource_limits().max_instances = 1;
        qos.resource_limits().max_samples_per_instance = 16;
        qos.resource_limits().allocated_samples = 16;
        qos.endpoint().history_memory_policy = rtps::PREALLOCATED_MEMORY_MODE;
    }

    ~Endpoint()
    {
        if (participant)
        {
            participant->delete_contained_entities();
            fd::DomainParticipantFactory::get_instance()->delete_participant(participant);
        }
    }

    unsigned incompatible()
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (std::chrono::steady_clock::now() < end)
        {
            unsigned count = 0;
            if (writer)
            {
                fd::OfferedIncompatibleQosStatus status;
                writer->get_offered_incompatible_qos_status(status);
                count = status.total_count;
                if (count)
                {
                    ensure(status.last_policy_id == fd::RELIABILITY_QOS_POLICY_ID);
                }
            }
            else
            {
                fd::RequestedIncompatibleQosStatus status;
                reader->get_requested_incompatible_qos_status(status);
                count = status.total_count;
                if (count)
                {
                    ensure(status.last_policy_id == fd::RELIABILITY_QOS_POLICY_ID);
                }
            }
            if (count)
            {
                return count;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error("Missing incompatible reliability event");
    }

    void match()
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        for (;;)
        {
            int count = 0;
            if (writer)
            {
                fd::PublicationMatchedStatus status;
                writer->get_publication_matched_status(status);
                count = status.current_count;
            }
            else
            {
                fd::SubscriptionMatchedStatus status;
                reader->get_subscription_matched_status(status);
                count = status.current_count;
            }
            if (count == 1)
            {
                return;
            }
            ensure(std::chrono::steady_clock::now() < end);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
};

unsigned sequence(const Sample& sample)
{
    unsigned value{};
    std::memcpy(&value, sample.value.data(), sizeof(value));
    ensure(sample.value.back() == value % 251);
    return value;
}

void fill(Sample& sample, unsigned value)
{
    sample.value.fill(value % 251);
    std::memcpy(sample.value.data(), &value, sizeof(value));
}

bool send(Endpoint& endpoint, unsigned value, bool loan)
{
    Sample local;
    void* memory = nullptr;
    Sample* sample = &local;
    if (loan)
    {
        if (endpoint.writer->loan_sample(memory) != ReturnCode::RETCODE_OK)
        {
            return false;
        }
        sample = static_cast<Sample*>(memory);
    }
    fill(*sample, value);
    const auto code = endpoint.writer->write(sample, rtps::c_InstanceHandle_Unknown);
    if (loan && code != ReturnCode::RETCODE_OK)
    {
        ensure(endpoint.writer->discard_loan(memory) == ReturnCode::RETCODE_OK);
    }
    return code == ReturnCode::RETCODE_OK;
}

std::vector<unsigned> take(Endpoint& endpoint, bool loan)
{
    std::vector<unsigned> values;
    if (loan)
    {
        fd::LoanableSequence<Sample> samples;
        fd::SampleInfoSeq infos;
        const auto code = endpoint.reader->take(samples, infos);
        if (code == ReturnCode::RETCODE_OK)
        {
            try
            {
                ensure(!samples.has_ownership());
                for (int index = 0; index < samples.length(); ++index)
                {
                    if (infos[index].valid_data)
                    {
                        values.push_back(sequence(samples[index]));
                    }
                }
            }
            catch (...)
            {
                endpoint.reader->return_loan(samples, infos);
                throw;
            }
            ensure(endpoint.reader->return_loan(samples, infos) == ReturnCode::RETCODE_OK);
        }
        else
        {
            ensure(code == ReturnCode::RETCODE_NO_DATA);
        }
    }
    else
    {
        Sample sample;
        fd::SampleInfo info;
        while (endpoint.reader->take_next_sample(&sample, &info) == ReturnCode::RETCODE_OK)
        {
            if (info.valid_data)
            {
                values.push_back(sequence(sample));
            }
        }
    }
    return values;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        ensure(argc == 4);
        const std::string mode = argv[1];
        const bool sending = std::string(argv[2]) == "writer";
        const std::filesystem::path folder = argv[3];
        ensure(mode == "udp" || mode == "shm" || mode == "sharing" || mode == "loan"
               || mode == "best" || mode == "mismatch");
        Endpoint endpoint(mode, sending, folder.string());
        if (mode == "mismatch")
        {
            const auto events = endpoint.incompatible();
            std::ofstream report(folder / (sending ? "writer.json" : "reader.json"));
            report << "{\"passed\":true,\"incompatible_reliability_events\":" << events << "}";
            report.close();
            ensure(static_cast<bool>(report));
            // Discovery notifications are asynchronous on both participants.
            // Keep this endpoint alive until its peer has observed its own event.
            const auto peer = folder / (sending ? "reader.json" : "writer.json");
            const auto acknowledged = std::chrono::steady_clock::now() + std::chrono::seconds(8);
            while (!std::filesystem::exists(peer))
            {
                ensure(std::chrono::steady_clock::now() < acknowledged);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return 0;
        }
        endpoint.match();
        const auto ready_limit = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        if (sending)
        {
            while (!std::filesystem::exists(folder / "warmup"))
            {
                ensure(std::chrono::steady_clock::now() < ready_limit);
                send(endpoint, 100, mode == "loan");
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
        }
        else
        {
            bool ready = false;
            while (!ready)
            {
                ensure(std::chrono::steady_clock::now() < ready_limit);
                for (auto value : take(endpoint, mode == "loan"))
                {
                    ready = ready || value == 100;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            mark(folder / "warmup");
        }
        if (!sending)
        {
            wait_file(folder / "burst");
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::vector<unsigned> first;
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (first.empty() && std::chrono::steady_clock::now() < limit)
            {
                first = take(endpoint, mode == "loan");
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            ensure(!first.empty() && first.size() <= 4);
            mark(folder / "drained");
            bool recovered = false;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!recovered && std::chrono::steady_clock::now() < end)
            {
                for (auto value : take(endpoint, mode == "loan"))
                {
                    recovered = recovered || value == 999;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            ensure(recovered);
            std::ofstream report(folder / "reader.json");
            report << "{\"passed\":true,\"slow_reader_samples\":" << first.size()
                   << ",\"after_drain_received\":999,\"reader_loan_returned\":"
                   << (mode == "loan" ? "true" : "false") << "}";
            mark(folder / "done");
        }
        else
        {
            unsigned writes = 0, failures = 0;
            for (unsigned value = 0; value < 32; ++value)
            {
                if (send(endpoint, value, mode == "loan"))
                {
                    ++writes;
                }
                else
                {
                    ++failures;
                }
            }
            ensure(writes > 0);
            mark(folder / "burst");
            wait_file(folder / "drained");
            ensure(send(endpoint, 999, mode == "loan"));
            wait_file(folder / "done");
            unsigned held = 0;
            if (mode == "loan")
            {
                std::vector<void*> loans;
                void* memory{};
                while (loans.size() < 64
                       && endpoint.writer->loan_sample(memory) == ReturnCode::RETCODE_OK)
                {
                    loans.push_back(memory);
                }
                ensure(!loans.empty() && loans.size() < 64);
                held = loans.size();
                for (auto& item : loans)
                {
                    ensure(endpoint.writer->discard_loan(item) == ReturnCode::RETCODE_OK);
                }
                ensure(endpoint.writer->loan_sample(memory) == ReturnCode::RETCODE_OK);
                ensure(endpoint.writer->discard_loan(memory) == ReturnCode::RETCODE_OK);
            }
            std::ofstream report(folder / "writer.json");
            report << "{\"passed\":true,\"writes\":" << writes
                   << ",\"bounded_write_failures\":" << failures
                   << ",\"serialization_calls\":" << serialized_count
                   << ",\"exhausted_and_returned_loans\":" << held << "}";
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
