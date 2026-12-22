"""Evaluate externally observed flash/click events. Does not collect or manufacture data.

Use one external time base for four observed edges. Each CSV row is one numbered
stimulus. Output timings are the phone display and speaker, not Android callbacks.
An absent scheduled event must be retained as a row with a missing field.
"""
import argparse
import csv
import math
from pathlib import Path
import statistics

FIELDS=('event','source_flash_ms','source_click_ms','display_ms','speaker_ms')

def metrics(path, profile, uncertainty_ms, minimum=20):
    if profile not in ('lan','wan') or not math.isfinite(uncertainty_ms) or uncertainty_ms<0 or minimum<2:
        raise ValueError('invalid measurement settings')
    with Path(path).open(newline='') as f:
        rows=csv.DictReader(f)
        if tuple(rows.fieldnames or ())!=FIELDS:raise ValueError('unexpected CSV header')
        seen=[];video=[];audio=[];skew=[]
        for r in rows:
            try:
                idx=int(r['event'])
                a,b,c,d=(float(r[k]) for k in FIELDS[1:])
            except (TypeError,ValueError) as e:raise ValueError('missing/non-numeric event observation') from e
            if None in r or not all(map(math.isfinite,(a,b,c,d))) or c<a or d<b:
                raise ValueError('invalid physical event timing')
            if seen and (idx!=seen[-1][0]+1 or min(a-seen[-1][1],b-seen[-1][2],c-seen[-1][3],d-seen[-1][4])<=0):
                raise ValueError('events are missing, duplicated, or unordered')
            seen.append((idx,a,b,c,d)); video.append(c-a); audio.append(d-b)
            # Difference of path delays. Do not attribute source-stimulus skew to the player.
            skew.append((d-b)-(c-a))
    if len(video)<minimum:raise ValueError('too few complete external observations')
    p95=lambda a:sorted(a)[math.ceil(len(a)*.95)-1]
    v95=p95(video); max_skew=max(map(abs,skew)); budget=300 if profile=='lan' else 800
    # uncertainty_ms must bound each timestamp. A delay uses two edges;
    # the A/V differential uses four, so do not award a pass using point estimates alone.
    return dict(n=len(video),video_p95_ms=v95,audio_p95_ms=p95(audio),
                av_abs_p95_ms=p95(list(map(abs,skew))),av_abs_max_ms=max_skew,
                latency_budget_ms=budget,per_edge_uncertainty_ms=uncertainty_ms,
                latency_upper_ms=v95+2*uncertainty_ms,av_upper_ms=max_skew+4*uncertainty_ms,
                within_bounds=(v95+2*uncertainty_ms<=budget and max_skew+4*uncertainty_ms<=50))

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('csv');p.add_argument('--profile',choices=('lan','wan'),required=True)
    p.add_argument('--per-edge-uncertainty-ms',type=float,required=True)
    p.add_argument('--minimum',type=int,default=20)
    p.add_argument('--instrument',required=True,help='external device and measurement setup (not app clocks)')
    a=p.parse_args()
    if not a.instrument.strip():p.error('external instrument description required')
    try:result=metrics(a.csv,a.profile,a.per_edge_uncertainty_ms,a.minimum)
    except (ValueError,OSError) as e:p.error(str(e))
    print('instrument:',a.instrument)
    print(' '.join(f'{k}={v}' for k,v in result.items()))
    raise SystemExit(0 if result['within_bounds'] else 1)
