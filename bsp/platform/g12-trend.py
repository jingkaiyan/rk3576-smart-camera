"""Produce a CSV curve. Incomplete DMA walks never contribute a byte total."""
import csv
import json
import sys
from pathlib import Path


def curve(path):
    ids = None
    previous = -1
    with path.open() as src, path.with_suffix('.csv').open('w') as dst:
        writer = csv.writer(dst)
        writer.writerow('elapsed_ms fd rss_kib pss_kib minor major unavailable unique_dma dma_bytes cma_free_kib slab_kib psi_some_us'.split())
        for line in src:
            row = json.loads(line)
            now = row['monotonic_ms']
            procs = row['processes']
            current = sorted((p['pid'],p['start_ticks']) for p in procs)
            if ids is None:
                ids, first = current, now
            if not current or current != ids or now <= previous:
                raise ValueError('changed participants or nonmonotonic input')
            previous = now
            totals = [sum(p[k] for p in procs) for k in (
                'fd_count','rss_kib','pss_kib','minor_faults','major_faults','unreadable')]
            writer.writerow([now-first,*totals,row['unique_dmabuf_seen'],row['unique_dmabuf_bytes'],
                             row['cma_free_kib'],row['slab_kib'],row['psi_some_total_us']])
        if not ids:
            raise ValueError('empty sample')


if __name__ == '__main__':
    curve(Path(sys.argv[1]))
