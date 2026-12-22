"""Check captured ioctl ordering; report uncovered evidence as inconclusive."""
from pathlib import Path
import json
import sys


def analyze(path):
    events = []
    for line in path.read_text(errors='replace').splitlines():
        if not line.startswith('RKBUF '):
            continue
        parts = line.split()
        if len(parts) != 9:
            raise ValueError('Malformed audit event')
        _, stamp, name, fd, a, b, c, d, ret = parts
        events.append((int(stamp), name, *map(int, (fd, a, b, c, d, ret))))
    events.sort(key=lambda event: event[0])
    exports, handles, framebuffers = {}, {}, {}
    active, pending, leased = {}, {}, {}
    violations, holds = [], []
    dequeues = commits = peak = flagged = 0
    covered_queues = 0
    queued = set()
    for stamp, name, fd, a, b, c, d, ret in events:
        if name == 'EXPORT':
            exports[(fd, a)] = c
        elif name == 'IMPORT':
            handles[(fd, a)] = b
        elif name == 'FRAMEBUFFER':
            framebuffers[a] = (handles.get((fd, b)), c)
        elif name == 'PLANE_BEGIN':
            pending[(fd, a)] = (b, *framebuffers.get(b, (None, 0)))
        elif name == 'PLANE_DONE':
            pending.pop((fd, a), None)
            if ret == 0:
                active[(fd, a)] = (b, *framebuffers.get(b, (None, 0)))
                if b and framebuffers.get(b, (None, 0))[1] == 0x3231564e:
                    commits += 1
        elif name == 'DEQUEUE':
            key = (fd, a)
            dequeues += 1
            flagged += bool(c & 0x40)
            if key in leased:
                violations.append({'kind': 'duplicate_dequeue', 'buffer': a})
            if key not in queued:
                violations.append({'kind': 'dequeue_without_queue', 'buffer': a})
            queued.discard(key)
            leased[key] = stamp
            peak = max(peak, len(leased))
        elif name == 'QUEUE_BEGIN':
            key = (fd, a)
            inode = exports.get(key)
            if key in leased:
                covered_queues += 1
                holds.append((stamp - leased.pop(key)) / 1e6)
            for phase, planes in (('active', active), ('pending', pending)):
                for (drm_fd, plane), (fb, scanout_inode, fmt) in planes.items():
                    if inode and scanout_inode == inode and fmt == 0x3231564e:
                        violations.append({'kind': 'queue_while_' + phase,
                                           'buffer': a, 'plane': plane, 'fb': fb})
        elif name == 'QUEUE_DONE' and ret == 0:
            queued.add((fd, a))
    mapped_video_fbs = sum(fmt == 0x3231564e and inode in exports.values()
                           for inode, fmt in framebuffers.values())
    coverage = dequeues > 30 and commits > 15 and mapped_video_fbs > 1 and covered_queues > 20
    return {'status': 'passed' if coverage and not violations else 'failed' if violations else 'inconclusive',
            'events': len(events), 'dequeued_frames': dequeues, 'video_commits': commits,
            'mapped_video_framebuffers': mapped_video_fbs,
            'checked_requeues': covered_queues, 'peak_leased_buffers': peak,
            'maximum_hold_ms': max(holds, default=0), 'driver_error_frames': flagged,
            'violations': violations, 'scope': 'this bounded run; original sensor mode only'}


if __name__ == '__main__':
    result = analyze(Path(sys.argv[1]))
    print(json.dumps(result, indent=2))
    sys.exit(0 if result['status'] == 'passed' else 1)
