"""Join process-scoped DMA-BUF snapshots with RKTRACE1 leases and VB2 returns."""
import csv
import json
import sys
from collections import defaultdict
from pathlib import Path


def analyze(root):
    snapshots = []
    sizes, identities = {}, {}
    for line in (root / 'memory.log').read_text().splitlines():
        sample = json.loads(line)
        if sample['unique_dmabuf_bytes'] is None:
            continue
        refs = defaultdict(set)
        for proc in sample['processes']:
            pid=proc["pid"]
            if identities.setdefault(pid,proc["start_ticks"])!=proc["start_ticks"]:
                raise ValueError("PID reused")
            for obj in proc['dmabuf_refs']:
                refs[obj['inode']].add(proc['pid'])
                if sizes.setdefault(obj["inode"],obj["bytes"])!=obj["bytes"]:
                    raise ValueError("conflicting DMA capacity")
        snapshots.append((sample['monotonic_ms'] * 1000000, refs))
    if not snapshots:
        raise ValueError('no complete fd snapshots')
    events = defaultdict(dict)
    with (root / 'frames.rkt').open() as f:
        header = next(f).split()
        if len(header)!=5 or header[0] != 'RKTRACE1' or any(map(int, header[2:4])) or int(header[1])>32768:
            raise ValueError('incomplete trace')
        count=0
        for line in f:
            count+=1
            ns, gen, token, value, lost, seq, slot, pid, stage = map(int, line.split())
            if lost:
                raise ValueError('trace loss')
            if stage not in (1, 2, 3, 14, 15):
                continue
            frame = events[gen, token, seq, slot]
            key = stage, pid
            if key in frame:
                raise ValueError('duplicate event')
            frame[key] = ns, value
        if count != int(header[1]):
            raise ValueError('truncated trace')
    with (root / 'frames.csv').open() as f:
        frames = list(csv.DictReader(f))
    returns = {int(r['sequence']): int(r['return_ns'] or 0) for r in frames}
    if len(returns) != len(frames):
        raise ValueError('ambiguous sequence')
    slots = {}
    rows = []
    with (root / 'joined.csv').open() as f:
        for item in csv.DictReader(f):
            k = tuple(int(item[x]) for x in ('generation','token','sequence','ipc_slot'))
            gen, token, seq, slot = k
            end = returns[seq]
            if not end:
                continue
            frame = events[k]
            owners = [pid for stage, pid in frame if stage == 1]
            if len(owners) != 1:
                raise ValueError('ambiguous owner')
            owner = owners[0]
            begin = frame[1, owner][0]
            stamp, inode = frame[15, owner]
            if not inode or slots.setdefault((gen, slot), inode) != inode or not begin <= stamp <= end:
                raise ValueError('DMA identity changed or outside lease')
            sample_time, refs = min(snapshots, key=lambda s: abs(s[0]-begin))
            peers = {pid for stage, pid in frame if stage == 2}
            if not peers or any({pid for s,pid in frame if s == stage} != peers for stage in (14,3)):
                raise ValueError('missing or unmatched ACK')
            for peer in sorted(peers):
                rx, ack, release = [frame[x, peer][0] for x in (2,14,3)]
                if not stamp <= rx <= ack <= release <= end:
                    raise ValueError('invalid release order')
                rows.append((*k, inode, owner, peer, begin, rx, ack, release, end,
                             sample_time, int(owner in refs[inode]), int(peer in refs[inode])))
    if not rows:
        raise ValueError('no complete leases')
    # Optional positive identification only. A debugfs snapshot is not an ACK.
    devices = {}
    objects = root/'objects.log'
    if objects.exists() and (root/'objects.status').read_text().strip() == 'ok':
        kernel = {}
        for line in objects.read_text().splitlines():
            inode, size, count, exporter, dev = line.split()
            if int(inode) in kernel:
                raise ValueError('ambiguous kernel identity')
            kernel[int(inode)] = (int(size), int(count), exporter, dev)
        for inode in set(slots.values()):
            if inode not in kernel or sizes.get(inode)!=kernel[inode][0]:
                raise ValueError('missing object or inconsistent kernel capacity')
            devices[inode] = kernel[inode]
        with (root/'devices.csv').open('w') as f:
            out = csv.writer(f)
            out.writerow('inode bytes kernel_refs exporter devices'.split())
            for inode, info in sorted(devices.items()):
                out.writerow((inode,*info))
    if not all(row[-2] for row in rows):
        raise ValueError('capture owner fd not observed')
    with (root / 'leases.csv').open('w') as f:
        out = csv.writer(f)
        out.writerow('generation token sequence slot inode owner peer start_ns rx_ns ack_ns release_ns qbuf_ns snapshot_ns owner_seen peer_seen'.split())
        out.writerows(rows)
    return dict(kernel_objects=len(devices), slots=len(slots), references=len(rows), snapshots=len(snapshots),
                owner_seen=sum(r[-2] for r in rows), peer_seen=sum(r[-1] for r in rows),
                min_release_lead_us=min(r[11]-r[10] for r in rows)/1000)


if __name__ == '__main__':
    print(json.dumps(analyze(Path(sys.argv[1]))))
