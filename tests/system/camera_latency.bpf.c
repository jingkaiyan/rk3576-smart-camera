// RK3576 Linux 6.1: tracepoint offsets are verified by the board launcher.
#include <linux/bpf.h>
#include <bpf/bpf_helpers.h>
#define ARRAY(name, n) struct { __uint(type, BPF_MAP_TYPE_ARRAY); __uint(max_entries,n); \
    __type(key,__u32); __type(value,__u64); } name SEC(".maps")
ARRAY(config,4);
static __always_inline __u32 setting(__u32 i) {
    __u64 *v=bpf_map_lookup_elem(&config,&i);
    return v ? *v : ~0U;
}
ARRAY(started, 32);
ARRAY(hist, 3072);
ARRAY(counts, 14);
struct { __uint(type, BPF_MAP_TYPE_HASH); __uint(max_entries, 512);
    __type(key,__u32); __type(value,__u64); } targets SEC(".maps");
static __always_inline void count(__u32 i) {
    __u64 *v = bpf_map_lookup_elem(&counts,&i);
    if (v) __sync_fetch_and_add(v,1);
}
static __always_inline void finish(__u64 *t, int group, int scale) {
    if (!t || !*t) return;
    __u64 ns = bpf_ktime_get_ns() - *t;
    *t = 0;
    __u64 bucket = ns / scale;
    __u32 i = group*1024 + (bucket > 1023 ? 1023 : bucket);
    __u64 *v = bpf_map_lookup_elem(&hist,&i);
    if (v) __sync_fetch_and_add(v,1);
}
struct video { __u64 hdr; __u32 minor,index; };
SEC("tracepoint/v4l2/v4l2_dqbuf")
int dequeue(struct video *e) {
    if (e->minor != setting(0) || e->index >= 32) return 0;
    __u32 i=e->index;
    __u64 *t=bpf_map_lookup_elem(&started,&i);
    if(t) *t=bpf_ktime_get_ns();
    return 0;
}
SEC("tracepoint/v4l2/v4l2_qbuf")
int queue(struct video *e) {
    if (e->minor != setting(0) || e->index >= 32) return 0;
    __u32 i=e->index;
    finish(bpf_map_lookup_elem(&started,&i),0,100000);
    return 0;
}
SEC("tracepoint/sched/sched_wakeup")
int wake(__u32 *ctx) {
    __u32 tid=ctx[6];
    __u64 *t=bpf_map_lookup_elem(&targets,&tid);
    if (t && !*t) *t=bpf_ktime_get_ns();
    return 0;
}
SEC("tracepoint/sched/sched_switch")
int run_task(__u32 *ctx) {
    __u32 tid=ctx[14];
    finish(bpf_map_lookup_elem(&targets,&tid),1,10000);
    return 0;
}
#define COUNTER(fn, path, index) SEC("tracepoint/" path) int fn(void *ctx) { count(index); return 0; }
COUNTER(mapped,"iommu/map",0)
COUNTER(unmapped,"iommu/unmap",1)
COUNTER(fault,"iommu/io_page_fault",2)
COUNTER(waiting,"dma_fence/dma_fence_wait_start",3)
COUNTER(reclaim,"vmscan/mm_vmscan_direct_reclaim_begin",4)
COUNTER(compact,"compaction/mm_compaction_isolate_migratepages",5)
COUNTER(writeback,"writeback/writeback_start",6)
COUNTER(done,"vb2/vb2_buf_done",7)
SEC("tracepoint/irq/irq_handler_entry")
int irq(__u32 *ctx) {
    if(ctx[2]==setting(1)) count(8);
    if(ctx[2]==setting(2) || ctx[2]==setting(3)) count(9);
    return 0;
}
// Linux 6.1: arg0 is struct request * on all three hooks.
// Pointer stays inside the transient map. First completion may be partial.
struct { __uint(type,BPF_MAP_TYPE_HASH); __uint(max_entries,2048);
    __type(key,__u64); __type(value,__u64); } requests SEC(".maps");

SEC("raw_tracepoint/block_rq_issue")
int io_issue(struct bpf_raw_tracepoint_args *ctx) {
    __u64 key=ctx->args[0],stamp=bpf_ktime_get_ns();
    count(10);
    if (bpf_map_update_elem(&requests,&key,&stamp,BPF_ANY)) count(11);
    return 0;
}
SEC("raw_tracepoint/block_rq_requeue")
int io_requeue(struct bpf_raw_tracepoint_args *ctx) {
    __u64 key=ctx->args[0];
    if (!bpf_map_delete_elem(&requests,&key)) count(12);
    return 0;
}
SEC("raw_tracepoint/block_rq_complete")
int io_complete(struct bpf_raw_tracepoint_args *ctx) {
    __u64 key=ctx->args[0];
    __u64 *p=bpf_map_lookup_elem(&requests,&key);
    if (!p) { count(13); return 0; }
    __u64 stamp=*p;
    if (!bpf_map_delete_elem(&requests,&key)) finish(&stamp,2,100000);
    return 0;
}
char LICENSE[] SEC("license") = "GPL";
