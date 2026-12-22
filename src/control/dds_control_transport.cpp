#include "dds_control_transport.hpp"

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
namespace dds = eprosima::fastdds::dds;
namespace rtps = eprosima::fastrtps::rtps;
using ReturnCode = eprosima::fastrtps::types::ReturnCode_t;
constexpr std::uint32_t encoded_size = sample_size + 4;

class FrameType final : public dds::TopicDataType
{
  public:
    FrameType()
    {
        setName("rkrobot::ControlFrame_v1");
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

    bool is_bounded() const override
    {
        return true;
    }
};

rtps::Locator_t locator(const std::string& address)
{
    in_addr parsed{};
    if (inet_pton(AF_INET, address.c_str(), &parsed) != 1 || parsed.s_addr == INADDR_ANY)
    {
        throw std::invalid_argument("DDS requires an explicit IPv4 address");
    }
    rtps::Locator_t result;
    result.kind = LOCATOR_KIND_UDPv4;
    eprosima::fastrtps::rtps::IPLocator::setIPv4(result, address);
    return result;
}

template <class Qos> void bound_history(Qos& qos)
{
    qos.reliability().kind = dds::RELIABLE_RELIABILITY_QOS;
    qos.reliability().max_blocking_time = {0, 5000000};
    qos.durability().kind = dds::VOLATILE_DURABILITY_QOS;
    qos.history().kind = dds::KEEP_LAST_HISTORY_QOS;
    qos.history().depth = 16;
    qos.resource_limits().max_samples = 16;
    qos.resource_limits().max_instances = 1;
    qos.resource_limits().max_samples_per_instance = 16;
    qos.resource_limits().allocated_samples = 16;
    qos.endpoint().history_memory_policy = rtps::PREALLOCATED_MEMORY_MODE;
}
} // namespace

struct Transport::Impl
{
    dds::TypeSupport type{new FrameType};
    dds::DomainParticipant* participant{nullptr};
    dds::DataWriter* writer{nullptr};
    dds::DataReader* reader{nullptr};

    ~Impl()
    {
        if (participant)
        {
            participant->delete_contained_entities();
            dds::DomainParticipantFactory::get_instance()->delete_participant(participant);
        }
    }

    void initialize(const Options& options, bool server)
    {
        const bool valid_name = !options.service.empty() && options.service.size() <= 32
                                && std::all_of(options.service.begin(),
                                               options.service.end(),
                                               [](unsigned char value)
                                               {
                                                   return (value >= 'a' && value <= 'z')
                                                          || (value >= '0' && value <= '9')
                                                          || value == '-';
                                               });
        if (options.domain > 100 || !valid_name)
        {
            throw std::invalid_argument("invalid DDS domain or service");
        }
        const auto local = locator(options.address);
        const auto peer = locator(options.peer);
        dds::DomainParticipantQos qos;
        qos.name(server ? "rkrobot-task-owner" : "rkrobot-task-client");
        qos.allocation().participants.initial = 4;
        qos.allocation().participants.maximum = 8;
        qos.allocation().participants.increment = 1;
        qos.allocation().readers.initial = 2;
        qos.allocation().readers.maximum = 4;
        qos.allocation().readers.increment = 1;
        qos.allocation().writers = qos.allocation().readers;
        auto udp = std::make_shared<eprosima::fastdds::rtps::UDPv4TransportDescriptor>();
        udp->interfaceWhiteList.push_back(options.address);
        qos.transport().use_builtin_transports = false;
        qos.transport().user_transports.push_back(udp);
        qos.wire_protocol().builtin.metatrafficUnicastLocatorList.push_back(local);
        qos.wire_protocol().builtin.initialPeersList.push_back(peer);
        qos.wire_protocol().default_unicast_locator_list.push_back(local);
        auto* factory = dds::DomainParticipantFactory::get_instance();
        participant = factory->create_participant(options.domain, qos);
        if (!participant || type.register_type(participant) != ReturnCode::RETCODE_OK)
        {
            throw std::runtime_error("DDS participant initialization failed");
        }
        const std::string prefix = "rkrobot/" + options.service + "/control/v1/";
        auto* request = participant->create_topic(
            prefix + "request", type.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        auto* response = participant->create_topic(
            prefix + "response", type.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        auto* publisher = participant->create_publisher(dds::PUBLISHER_QOS_DEFAULT);
        auto* subscriber = participant->create_subscriber(dds::SUBSCRIBER_QOS_DEFAULT);
        if (!request || !response || !publisher || !subscriber)
        {
            throw std::runtime_error("DDS endpoint initialization failed");
        }
        dds::DataWriterQos writer_qos;
        dds::DataReaderQos reader_qos;
        bound_history(writer_qos);
        bound_history(reader_qos);
        writer_qos.representation().m_value = {
            dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION};
        reader_qos.type_consistency().representation.m_value = {
            dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION};
        writer_qos.lifespan().duration = {5, 0};
        writer_qos.data_sharing().off();
        reader_qos.data_sharing().off();
        writer = publisher->create_datawriter(server ? response : request, writer_qos);
        reader = subscriber->create_datareader(server ? request : response, reader_qos);
        if (!writer || !reader)
        {
            throw std::runtime_error("DDS reader/writer initialization failed");
        }
    }
};

Transport::Transport(const Options& options, bool server)
    : impl_(std::make_unique<Impl>())
{
    impl_->initialize(options, server);
}

Transport::~Transport() = default;

bool Transport::send(Sample& sample)
{
    return impl_->writer->write(&sample, rtps::c_InstanceHandle_Unknown) == ReturnCode::RETCODE_OK;
}

bool Transport::take(Sample& sample)
{
    dds::SampleInfo info;
    const auto result = impl_->reader->take_next_sample(&sample, &info);
    return result == ReturnCode::RETCODE_OK && info.valid_data;
}

bool Transport::matched() const
{
    dds::PublicationMatchedStatus sent;
    dds::SubscriptionMatchedStatus received;
    impl_->writer->get_publication_matched_status(sent);
    impl_->reader->get_subscription_matched_status(received);
    return sent.current_count == 1 && received.current_count == 1;
}
} // namespace rkrobot::ddscontrol
