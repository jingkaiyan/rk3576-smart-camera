#!/usr/bin/env python3
"""Validate proposed design metadata; does not inspect code imports or run hardware."""
import argparse
import copy
import json
from pathlib import Path


def require(condition,message):
    if not condition:
        raise ValueError(message)


def validate_contract(c):
    require(c['schema_version']==1,'unsupported design schema')
    require(c['kind']=='architecture_design_contract_not_runtime_config','unexpected contract kind')
    require(c['production_media']=='GStreamer C/C++ API','production core must match V7')
    require(c['ui']=='Qt Quick','UI must match V7')
    modules={m['id']:m for m in c['modules']}
    require(len(modules)==len(c['modules']),'duplicate module ID')
    for module in modules.values():
        require(module['layer'] in c['layers'],'unknown layer')
        require(all(d in modules for d in module['dependencies']),'unknown module dependency')
        if module['layer']=='D0':
            require(not module['dependencies'] and not module['external'],'contracts must be framework-neutral')
        if module['layer']=='L2':
            require(all(modules[d]['layer']=='D0' for d in module['dependencies']),'platform imports higher-layer module')
        if module['layer']=='L3':
            require(all(modules[d]['layer'] in ('D0','L2','L3') for d in module['dependencies']),'engine imports business/UI')
        if module['layer']=='L4':
            require(all(modules[d]['layer']=='D0' for d in module['dependencies']) and not module['external'], 'application must depend on framework-neutral ports')
        if module['layer']=='L5':
            require(all(modules[d]['layer'] in ('D0','L4') for d in module['dependencies']), 'adapter bypasses application/contract boundary')
    visiting=set(); visited=set()
    def visit(name):
        require(name not in visiting,'dependency cycle at '+name)
        if name in visited:
            return
        visiting.add(name)
        for child in modules[name]['dependencies']:
            visit(child)
        visiting.remove(name); visited.add(name)
    for name in modules:
        visit(name)
    resources=set()
    for item in c['owners']:
        require(item['resource'] not in resources,'multiple owners declared for resource')
        resources.add(item['resource'])
        require(item['max_owners']==1 and item['owner'] in modules,'invalid unique resource owner')
    for resource in ('camera_source_0','audio_capture_0','audio_playback_sink_0','task_state','effective_configuration'):
        require(resource in resources,'missing owner for '+resource)
    queue_ids=set()
    for q in c['queues']:
        require(q['id'] not in queue_ids,'duplicate queue')
        queue_ids.add(q['id'])
        require(any(type(q.get(key)) is int and q[key]>0 for key in ('max_items','max_bytes','max_age_ms')), 'queue has no finite positive bound')
        require(bool(q.get('overflow')),'queue has no overflow action')
        if q['id'] in ('publish_packets','record_packets','jpeg_cache'):
            require(q.get('holds_raw_frame') is False, 'slow egress holds raw capture lease')
        if q['id']=='publish_packets':
            require(q['overflow']=='reconnect_at_keyframe_or_close','encoded congestion needs keyframe policy')
    for i in range(1,13):
        names=c['coverage'].get(f'R{i:02d}',[])
        require(names and all(m in modules for m in names),'missing requirement responsibility R'+str(i))
    for process in c['processes']:
        require(all(m in modules for m in process['members']),'process contains unknown module')
        if process['id']=='P1_P2':
            require(process['raw_buffer_sharing']=='forbidden','CGI must not share raw hardware buffers')
    require(c['ipc']['raw_fd_over_dds_or_http'] is False,'fd integers cannot be sent as remote hardware handles')
    require(c['runtime_behavior_verified'] is False,'design validation cannot certify runtime behavior')
    return {'modules':len(modules),'queues':len(queue_ids),'requirements':12,'acyclic':True}


def check_examples(profile,messages):
    require(profile['runtime_usable'] is False,'example profile must not enable runtime')
    require(profile['camera']['physical_count']==1,'hardware boundary changed')
    require(profile['camera']['role_selector']['must_resolve_at_runtime'] is True,'device hint must be resolved')
    if profile['audio']['state']=='unverified':
        for key in ('microphone_model','transport','amplifier_present','capture_pcm','playback_pcm'):
            require(profile['audio'][key] is None,'unverified audio fact was invented: '+key)
    require(profile['guards']['audio_tasks_require_verified_audio'] is True,'audio verification guard missing')
    require(messages['request']['arguments']['audio_required'] is True,'example should exercise audio guard')
    require(messages['rejection_if_audio_unverified']['error']=='CapabilityUnverified','missing capability rejection example')
    require(messages['accepted']['state']=='Accepted' and messages['started_after_real_progress']['state']=='Running','accepted/started semantics conflated')
    require(messages['started_after_real_progress']['remote_presented']=='unknown','local progress must not fake remote presentation')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,default=Path(__file__).resolve().parents[2])
    args=parser.parse_args()
    root=args.root
    c=json.loads((root/'tools/contracts/layer-contract.v1.json').read_text(encoding='utf-8'))
    p=json.loads((root/'tools/contracts/k7-device-profile.example.json').read_text(encoding='utf-8'))
    m=json.loads((root/'tools/contracts/message-examples.v1.json').read_text(encoding='utf-8'))
    report=validate_contract(c);check_examples(p,m)
    rejected=[]
    variants=[]
    bad=copy.deepcopy(c); bad['modules'][0]['dependencies']=['application'];variants.append(('reverse_import_or_cycle',bad))
    bad=copy.deepcopy(c); bad['owners'].append(copy.deepcopy(bad['owners'][0]));variants.append(('duplicate_camera_owner',bad))
    bad=copy.deepcopy(c); next(q for q in bad['queues'] if q['id']=='publish_packets')['holds_raw_frame']=True;variants.append(('raw_frame_in_slow_network',bad))
    bad=copy.deepcopy(c); bad['coverage'].pop('R06');variants.append(('missing_srt_responsibility',bad))
    bad=copy.deepcopy(c); next(q for q in bad['queues'] if q['id']=='command_queue').pop('max_items');variants.append(('unbounded_command_queue',bad))
    bad=copy.deepcopy(c); bad['modules'][2]['dependencies'].append('vision_engine');bad['modules'][4]['dependencies'].append('media_runtime');variants.append(('same_layer_dependency_cycle',bad))
    for name,bad in variants:
        try:
            validate_contract(bad)
        except ValueError:
            rejected.append(name)
        else:
            raise ValueError('invalid design was accepted: '+name)
    report.update(invalid_variants_rejected=rejected,device_profile='unverified_example_not_runtime',runtime_tested=False,source_imports_analyzed=False)
    print(json.dumps(report,ensure_ascii=False,indent=2))


if __name__=='__main__':
    main()
