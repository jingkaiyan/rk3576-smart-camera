#include "gst_encoded_consumer_limit.hpp"
#include "media_diagnostics.hpp"
#include <gst/gst.h>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char* detail)
{
    if (!condition)
    {
        throw std::runtime_error(detail);
    }
}
} // namespace

int main()
{
    gst_init(nullptr, nullptr);
    try
    {
        using namespace std::chrono_literals;
        rkrobot::NetworkQueueWatchdog queue;
        const rkrobot::NetworkQueueWatchdog::Time zero{};
        require(!queue.congested(false, zero), "idle queue must not fail");
        require(!queue.congested(true, zero), "one full snapshot must not fail");
        require(!queue.congested(true, zero + 499ms), "short keyframe burst must be tolerated");
        require(queue.congested(true, zero + 500ms), "sustained full queue must fail at bound");
        require(!queue.congested(false, zero + 501ms), "drained queue resets episode");
        require(!queue.congested(true, zero + 700ms), "new episode needs its own budget");
        require(!queue.congested(true, zero + 1199ms), "episodes must not accumulate");
        require(queue.congested(true, zero + 1200ms), "persistent congestion must still fail");
        require(!queue.congested(true, zero + 600ms),
                "clock discontinuity cannot reuse old duration");
        auto* element = gst_element_factory_make("fakesink", "secret-object-name");
        require(element != nullptr, "missing fakesink");
        auto* error = g_error_new_literal(
            GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_READ, "srt://secret-endpoint?passphrase=secret");
        auto* message = gst_message_new_error(GST_OBJECT(element), error, "secret debug path");
        g_error_free(error);
        const auto diagnostic = rkrobot::media_diagnostic(message);
        gst_message_unref(message);
        gst_object_unref(element);
        require(diagnostic.factory == "fakesink", "must use factory, not object name");
        require(diagnostic.domain == "resource", "wrong error domain");
        require(diagnostic.code == GST_RESOURCE_ERROR_READ, "wrong error code");

        error = g_error_new_literal(
            g_quark_from_static_string("secret-custom-domain"), 42, "secret message");
        message = gst_message_new_warning(nullptr, error, "secret debug");
        g_error_free(error);
        const auto warning = rkrobot::media_diagnostic(message);
        gst_message_unref(message);
        require(warning.factory.empty(), "null source must be supported");
        require(warning.domain == "external" && warning.code == 42,
                "unknown domains must not expose arbitrary text");
        message = gst_message_new_eos(nullptr);
        const auto eos = rkrobot::media_diagnostic(message);
        gst_message_unref(message);
        require(eos.domain.empty() && eos.factory.empty(), "EOS is not a diagnostic");
        require(rkrobot::media_diagnostic(nullptr).domain.empty(), "null message must be safe");
        for (const char* factory_name : {"appsrc", "fdsink"})
        {
            auto* origin = gst_element_factory_make(factory_name, nullptr);
            require(origin != nullptr, "Missing diagnostic fixture element");
            for (bool tagged : {false, true})
            {
                for (const auto code : {GST_RESOURCE_ERROR_NO_SPACE_LEFT, GST_RESOURCE_ERROR_READ})
                {
                    auto* error =
                        g_error_new_literal(GST_RESOURCE_ERROR, code, "private error text");
                    auto* message = tagged
                                        ? gst_message_new_error_with_details(
                                              GST_OBJECT(origin),
                                              error,
                                              nullptr,
                                              rkrobot::encoded_consumer_limit_details())
                                        : gst_message_new_error(GST_OBJECT(origin), error, nullptr);
                    g_error_free(error);
                    const auto info = rkrobot::media_diagnostic(message);
                    const bool expected = tagged && std::string(factory_name) == "appsrc"
                                          && code == GST_RESOURCE_ERROR_NO_SPACE_LEFT;
                    require((info.reason == rkrobot::MediaFailureReason::EncodedConsumerQueueLimit)
                                == expected,
                            "Queue provenance accepted a disk or untagged resource error");
                    gst_message_unref(message);
                }
            }
            auto* malformed = rkrobot::encoded_consumer_limit_details();
            gst_structure_set(malformed, "version", G_TYPE_UINT, 2u, nullptr);
            auto* error = g_error_new_literal(
                GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NO_SPACE_LEFT, "private text");
            auto* message =
                gst_message_new_error_with_details(GST_OBJECT(origin), error, nullptr, malformed);
            g_error_free(error);
            require(rkrobot::media_diagnostic(message).reason == rkrobot::MediaFailureReason::None,
                    "Unknown provenance schema was accepted");
            gst_message_unref(message);
            gst_object_unref(origin);
        }
        for (const char* factory : {"appsrc", "fdsink"})
        {
            auto* origin = gst_element_factory_make(factory, nullptr);
            auto* error = g_error_new_literal(
                GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NO_SPACE_LEFT, "private");
            auto* message = gst_message_new_error_with_details(
                GST_OBJECT(origin), error, nullptr, rkrobot::pcm_consumer_limit_details());
            g_error_free(error);
            const auto reason = rkrobot::media_diagnostic(message).reason;
            require((reason == rkrobot::MediaFailureReason::PcmConsumerQueueLimit)
                        == (std::string(factory) == "appsrc"),
                    "PCM provenance must distinguish a subscriber from a full disk");
            gst_message_unref(message);
            gst_object_unref(origin);
        }
        for (const char* factory : {"appsrc", "fdsink"})
        {
            auto* source = gst_element_factory_make(factory, nullptr);
            for (unsigned version : {1u, 2u})
            {
                auto* details = rkrobot::raw_consumer_limit_details();
                gst_structure_set(details, "version", G_TYPE_UINT, version, nullptr);
                auto* error = g_error_new_literal(
                    GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NO_SPACE_LEFT, "private");
                auto* message =
                    gst_message_new_error_with_details(GST_OBJECT(source), error, nullptr, details);
                g_error_free(error);
                const bool expected = version == 1 && std::string(factory) == "appsrc";
                require((rkrobot::media_diagnostic(message).reason
                         == rkrobot::MediaFailureReason::RawConsumerQueueLimit)
                            == expected,
                        "Raw queue provenance accepted an unknown version or a full disk");
                gst_message_unref(message);
            }
            gst_object_unref(source);
        }
        std::cout << "media diagnostics contract passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
