"""Join one main-stream session. All inputs are numeric timing events only."""
import collections
import math
import re
import statistics
import sys
from pathlib import Path

def fields(line):
    return {k:int(v) for k,v in re.findall(r'(\w+)=(-?\d+)',line)}

def join(prefix):
    parts=Path(prefix+'.skew').read_text().split()
    if len(parts)!=6:
        raise ValueError("need start and end calibration (time, offset, uncertainty); no latency result")
    first,offset,err,last,offset2,err2=map(float,parts)
    if not all(map(math.isfinite,(first,offset,err,last,offset2,err2))) or last<=first or min(err,err2)<0:
        raise ValueError("need two finite ordered calibration points with nonnegative uncertainties")
    print('offset ms',offset,offset2,'sampling uncertainty ms',max(err,err2))
    ev=collections.defaultdict(list)
    with Path(prefix+'.board').open() as lines:
        for line in lines:
            if not line.endswith('\n') or not line.strip():continue
            stage=line.split()[0]
            f=fields(line)
            if stage in ('g4_input','g4_output'):
                ev[stage,f['enc_pts']].append(f)
            elif stage in ('g4_video','g4_mux'):
                ev[stage,f['pts90']].append(f)
    frames=[]
    with Path(prefix+'.app').open() as lines:
        for line in lines:
            if not line.endswith('\n'):continue
            f=fields(line)
            if 'codecUs' in f:
                ev[line.split('stage=')[1].split()[0],f['codecUs']].append(f['ns'])
            if 'rxNs' in f and f['rxNs']>0:
                frames.append(f)
    def unique(stage,key):
        items=ev.get((stage,key),[])
        if len(items)!=1:
            raise KeyError(stage)
        return items[0]
    phone_pts=collections.Counter(f.get('pts90') for f in frames)
    ignored=collections.Counter()
    rows=[]
    for f in frames:
        try:
            pts=f['pts90']
            if phone_pts[pts]!=1:raise KeyError('duplicate_phone_pts')
            video=unique('g4_video',pts)
            mux=unique('g4_mux',pts)
            enc=mux['enc_pts']
            capture=unique('g4_input',enc)
            out=unique('g4_output',enc)
            t=video['wall_us']/1000
            if not first<=t<=last:raise KeyError('outside_calibration')
            skew=offset+(offset2-offset)*(t-first)/(last-first)
            delta=f['wall']-skew-f['monoNs']/1e6-t
            # ExoPlayer applies a fixed initial renderer offset before MediaCodec.
            codec=f['mediaUs']+1000000000000
            times=[capture['capture_ns']/1e6,capture['start_ns']/1e6,out['done_ns']/1e6,
                   mux['mux_ns']/1e6,video['mono_us']/1000]
            shift=times[-1]+delta
            times.extend(shift+x/1e6 for x in [f['rxNs'],unique('input',codec),unique('decode',codec),
                                               unique('present',codec)])
            if any(b<a for i,(a,b) in enumerate(zip(times,times[1:])) if i!=4):
                raise KeyError('nonmonotonic')
            if times[5]+max(err,err2)<times[4]:
                raise KeyError('cross_clock_reversal')
            rows.append((capture['generation'],capture['seq'],times))
        except KeyError as e:
            ignored[e.args[0]]+=1
    print('samples',len(frames),'matched',len(rows),'excluded',dict(ignored))
    if not rows:raise ValueError('no complete samples')
    print('calibrated software endpoints only; not sensor-to-photon or physical A/V sync')
    return rows

if __name__=='__main__':
    rows=join(sys.argv[1])
    for i,name in enumerate(['capture_to_input','encode','enqueue','mux_to_send','wire_to_first_PES',
                            'receive_to_codec','decode','render','total']):
        a=sorted(v[i+1]-v[i] if i<8 else v[-1]-v[0] for _,_,v in rows)
        print(name,'median_ms',round(statistics.median(a),2),'p95_ms',round(a[math.ceil(.95*len(a))-1],2))
    # Every available clock observation, including those without video trace
    # matches. Never replace absent audio samples with a zero offset.
    audio=[]
    fps=[]
    with Path(sys.argv[1]+'.app').open() as lines:
        for line in lines:
            f=fields(line)
            if 'avUs' in f and f['avUs']!=-(1<<63):
                audio.append(abs(f['avUs'])/1000)
            if 'fps' in f and 'height' in f:
                fps.append(f['fps'])
    if audio:
        print('audio_clock_samples',len(audio),'abs_p95_ms',sorted(audio)[math.ceil(.95*len(audio))-1],
              'abs_max_ms',max(audio))
    if fps:
        print('render_windows',len(fps),'mean_fps',round(statistics.mean(fps),2))
