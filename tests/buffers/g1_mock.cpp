// Only linked into the host test owner. memfd tests FD lifetime, not DMA coherency.
#include <gst/allocators/gstdmabuf.h>
#include <gst/app/gstappsrc.h>
#include <atomic>
#include <cassert>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <memory>

namespace {
struct Slot {
    int fd = memfd_create("g1-test-slot", MFD_CLOEXEC);
    std::atomic<bool> busy{false};
    ~Slot() { close(fd); }
};
struct Source {
    std::vector<std::shared_ptr<Slot>> pool;
    GstAllocator* allocator = gst_dmabuf_allocator_new();
    guint bytes{}, next{}, seq{};
    ~Source() { gst_object_unref(allocator); }
};
void supply(GstAppSrc* src, guint, gpointer ptr)
{
    auto& state=*static_cast<Source*>(ptr);
    g_usleep(4000);
    auto& pool=state.pool;
    for (unsigned i=0;i<pool.size();++i) {
        auto& s=pool[state.next++ % pool.size()];
        if (s->busy.exchange(true)) continue;
        auto* m=gst_dmabuf_allocator_alloc(state.allocator,dup(s->fd),state.bytes);
        assert(m);
        gst_mini_object_set_qdata(GST_MINI_OBJECT(m),g_quark_from_static_string("g1-slot"),
            new std::shared_ptr<Slot>(s),[](gpointer p){
                auto* ref=static_cast<std::shared_ptr<Slot>*>(p);
                (*ref)->busy.store(false);
                delete ref;
            });
        auto* buf=gst_buffer_new();
        gst_buffer_append_memory(buf,m);
        GST_BUFFER_OFFSET(buf)=state.seq++;
        GST_BUFFER_PTS(buf)=gst_util_get_timestamp()-gst_element_get_base_time(GST_ELEMENT(src));
        gst_app_src_push_buffer(src,buf);
        return;
    }
}
}
GstElement* g1_mock_pipeline(unsigned count, unsigned bytes)
{
    auto* pipeline=gst_parse_launch("appsrc name=g1 is-live=true format=time ! "
        "appsink name=frames sync=false max-buffers=1 drop=false enable-last-sample=false",nullptr);
    auto* src=gst_bin_get_by_name(GST_BIN(pipeline),"g1");
    auto* state=new Source;
    state->bytes=bytes;
    for(unsigned i=0;i<count;++i) {
        auto slot=std::make_shared<Slot>();
        assert(slot->fd>=0 && ftruncate(slot->fd,bytes)==0);
        state->pool.push_back(slot);
    }
    GstAppSrcCallbacks callbacks{};
    callbacks.need_data=supply;
    gst_app_src_set_callbacks(GST_APP_SRC(src),&callbacks,state,
        [](gpointer p){delete static_cast<Source*>(p);});
    gst_object_unref(src);
    return pipeline;
}
