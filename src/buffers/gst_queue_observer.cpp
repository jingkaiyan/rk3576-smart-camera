#include "gst_queue_observer.hpp"
#include <atomic>
#include <stdexcept>

namespace rkrobot
{
struct GstQueueObserver::State
{
    std::atomic<std::uint64_t> input{0}, output{0}, overruns{0};

    struct Context
    {
        std::shared_ptr<State> state;
        bool input;
    };

    static GstPadProbeReturn count(GstPad*, GstPadProbeInfo* info, gpointer value)
    {
        const auto& context = *static_cast<Context*>(value);
        std::uint64_t count = 0;
        if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        {
            count = 1;
        }
        else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
        {
            count = gst_buffer_list_length(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
        }
        (context.input ? context.state->input : context.state->output).fetch_add(count);
        return GST_PAD_PROBE_OK;
    }
};

GstQueueObserver::GstQueueObserver() = default;

GstQueueObserver::~GstQueueObserver()
{
    detach();
}

void GstQueueObserver::attach(GstElement* queue)
{
    if (queue_)
    {
        throw std::logic_error("Queue observer already attached");
    }
    auto* factory = queue ? gst_element_get_factory(queue) : nullptr;
    if (!factory
        || std::string(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))) != "queue")
    {
        throw std::invalid_argument("Queue observer requires a queue element");
    }
    state_ = std::make_shared<State>();
    final_ = {};
    queue_ = GST_ELEMENT(gst_object_ref(queue));
    input_ = gst_element_get_static_pad(queue, "sink");
    output_ = gst_element_get_static_pad(queue, "src");
    const auto type =
        static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST);
    auto destroy = [](gpointer p)
    {
        delete static_cast<State::Context*>(p);
    };
    input_probe_ =
        gst_pad_add_probe(input_, type, State::count, new State::Context{state_, true}, destroy);
    output_probe_ =
        gst_pad_add_probe(output_, type, State::count, new State::Context{state_, false}, destroy);
    signal_ = g_signal_connect_data(
        queue_,
        "overrun",
        G_CALLBACK(+[](GstElement*, gpointer value)
                   {
                       ++(*static_cast<std::shared_ptr<State>*>(value))->overruns;
                   }),
        new std::shared_ptr<State>(state_),
        +[](gpointer value, GClosure*)
        {
            delete static_cast<std::shared_ptr<State>*>(value);
        },
        static_cast<GConnectFlags>(0));
}

QueueObservation GstQueueObserver::snapshot() const
{
    if (!queue_)
    {
        return final_;
    }
    QueueObservation result;
    result.output = state_->output.load();
    result.input = state_->input.load();
    result.overruns = state_->overruns.load();
    g_object_get(queue_, "current-level-buffers", &result.pending, nullptr);
    return result;
}

void GstQueueObserver::detach()
{
    if (!queue_)
    {
        return;
    }
    final_ = snapshot();
    gst_pad_remove_probe(input_, input_probe_);
    gst_pad_remove_probe(output_, output_probe_);
    g_signal_handler_disconnect(queue_, signal_);
    gst_object_unref(input_);
    gst_object_unref(output_);
    gst_object_unref(queue_);
    input_ = output_ = nullptr;
    queue_ = nullptr;
    state_.reset();
}
} // namespace rkrobot
