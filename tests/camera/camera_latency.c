#include <bpf/libbpf.h>
#include <bpf/bpf.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(int argc,char **argv) {
    if(argc < 2) return 2;
    struct bpf_object *o=bpf_object__open_file("camera_latency.bpf.o",NULL);
    if(!o || bpf_object__load(o)) return 1;
    /* Legacy A2 launcher verifies these defaults. G2 supplies discovered IDs. */
    const char *keys[]={"K7_MINOR","K7_CIF","K7_NPU0","K7_NPU1"};
    unsigned long long ids[]={51,83,50,51};
    int config=bpf_object__find_map_fd_by_name(o,"config");
    for(unsigned i=0;i<4;i++){
        const char *arg=getenv(keys[i]);
        if(arg){
            char *end=NULL;
            ids[i]=strtoull(arg,&end,10);
            if(!*arg || *end || ids[i]>0xffffffffULL) return 2;
        }
        if(bpf_map_update_elem(config,&i,&ids[i],BPF_ANY)) return 1;
    }
    int tasks=bpf_object__find_map_fd_by_name(o,"targets");
    for(int i=2;i<argc;i++){
        unsigned tid=atoi(argv[i]);
        unsigned long long zero=0;
        if(bpf_map_update_elem(tasks,&tid,&zero,BPF_ANY)) return 1;
    }
    struct bpf_link *links[24];
    int n=0;
    struct bpf_program *p;
    int io=getenv("K7_BLOCK_TRACE") && !strcmp(getenv("K7_BLOCK_TRACE"),"1");
    bpf_object__for_each_program(p,o) {
        if(!io && !strncmp(bpf_program__name(p),"io_",3)) continue;
        if(n>=24) return 1;
        links[n]=bpf_program__attach(p);
        if(!links[n] || libbpf_get_error(links[n])) return 1;
        n++;
    }
    sleep(atoi(argv[1]));
    while(n) bpf_link__destroy(links[--n]);
    int hist=bpf_object__find_map_fd_by_name(o,"hist");
    for(unsigned group=0; group<(io?3U:2U); group++){
        unsigned long long bins[1024],total=0,sum=0;
        for(unsigned i=0;i<1024;i++){
            unsigned k=1024*group+i;
            if(bpf_map_lookup_elem(hist,&k,&bins[i])) return 1;
            total+=bins[i];
        }
        if(group==2 && !total) puts("block_first samples=0");
        int median=0;
        for(unsigned i=0;i<1024 && total;i++){
            sum+=bins[i];
            if(!median && sum*2>=total) {
                printf("%s p50_us%s%u\n",group==2?"block_first":group?"wake":"hold",
                       i==1023?">=":"<",(i+(i!=1023))*(group==1?10:100));
                median=1;
            }
            if(sum*100>=total*99){
                printf("%s samples=%llu p99_us%s%u\n",group==2?"block_first":group?"wake":"hold",total,
                       i==1023?">=":"<",(i+(i!=1023))*(group==1?10:100));
                break;
            }
        }
    }
    const char *names[]={"map","unmap","fault","fence_wait","reclaim","isolate","writeback","vb2_done","cif_irq","npu_irq","block_issue","block_map_failed","block_requeued","block_unmatched"};
    int fd=bpf_object__find_map_fd_by_name(o,"counts");
    for(unsigned i=0;i<(io?14U:10U);i++){
        unsigned long long v;
        if(bpf_map_lookup_elem(fd,&i,&v)) return 1;
        printf("%s=%llu ",names[i],v);
    }
    puts("");
    bpf_object__close(o);
    return 0;
}
