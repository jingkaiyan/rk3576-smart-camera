#include <bpf/bpf.h>
#include <linux/bpf.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    int map = bpf_map_create(BPF_MAP_TYPE_ARRAY, "k7_probe", 4, 4, 1, NULL);
    if (map < 0) { perror("bpf_map_create"); return 1; }
    unsigned key = 0, value = 42, readback = 0;
    int error = bpf_map_update_elem(map, &key, &value, BPF_ANY);
    if (!error) error = bpf_map_lookup_elem(map, &key, &readback);
    close(map);
    if (error || readback != value) { perror("bpf map roundtrip"); return 1; }
    struct bpf_insn program[] = {
        { .code = BPF_ALU64 | BPF_MOV | BPF_K, .dst_reg = BPF_REG_0, .imm = 0 },
        { .code = BPF_JMP | BPF_EXIT }
    };
    int fd = bpf_prog_load(BPF_PROG_TYPE_SOCKET_FILTER, "k7_probe", "GPL",
                           program, 2, NULL);
    if (fd < 0) { perror("bpf_prog_load"); return 1; }
    close(fd);
    puts("BPF map roundtrip and socket-filter program load passed");
    return 0;
}
