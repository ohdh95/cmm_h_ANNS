"""Join an ordered CXL calibration scan to physical NAND service events."""
import argparse
from collections import defaultdict
import csv
import json
from pathlib import Path
import random

from evidence import need

AUX_PPA = 1 << 63
MASK = (1 << 64)-1
FIELDS = ('batch','worker','buffer_offset','gpa','lpn','channel','lun','plane','block','page','expected_value')


def page_value(seed, index):
    x = (seed + index * 0x9e3779b97f4a7c15) & MASK
    x = ((x ^ (x >> 30))*0xbf58476d1ce4e5b9) & MASK
    x = ((x ^ (x >> 27))*0x94d049bb133111eb) & MASK
    return (x ^ (x >> 31)) | 1


def service_reads(path, count, require_ppa=True):
    """Return one validated 40-us interval per actual demand NAND read."""
    with Path(path).open() as stream:
        header = stream.readline()
        need(header.startswith('# '), 'missing Cylon trace header')
        metadata = json.loads(header[2:])
        need(metadata['schema']=='ispass-events-v2' and metadata['engine']=='v2'
             and metadata['complete'] and metadata['dropped']==metadata['clock_errors']==0
             and metadata['model_clock']=='QEMU_CLOCK_REALTIME', 'wrong or incomplete device trace')
        issued, starts, ends = {}, {}, {}
        observed = 0
        for row in csv.DictReader(stream):
            observed += 1
            kind=row['event_type']
            need(row['read_type']=='cxl_demand_read' and row['merged_request']=='0',
                 'write, non-demand event or merged request in the measured trace')
            if kind not in {'nand_issued','nand_service_start','nand_completed'}:
                continue
            key = (int(row['request_id']), int(row['fill_id']))
            lpn=int(row['page_id'])
            if kind=='nand_issued':
                need(key not in issued, 'duplicated NAND issue')
                issued[key]=lpn
                continue
            start,end,ch,lun,aux=(int(row[f]) for f in ('model_start_ns','model_end_ns','channel_id','lun_id','aux'))
            need(end-start==40000 and 0<=ch<8 and 0<=lun<8, 'wrong service time or physical resource')
            need(row['scheduled_event']==('1' if kind=='nand_service_start' else '0'), 'wrong service marker')
            if aux & AUX_PPA:
                block,page,plane=aux&65535,(aux>>16)&65535,(aux>>40)&255
                need(((aux>>56)&127, (aux>>48)&255)==(ch,lun) and plane==0 and block<1536 and page<256,
                     'trace PPA disagrees with physical geometry')
            else:
                need(not require_ppa, 'running QEMU does not export the full traced PPA')
                block,page,plane=None,None,None
            table=starts if kind=='nand_service_start' else ends
            need(key not in table, 'duplicate model service endpoint')
            table[key]=dict(request_id=key[0],lpn=lpn,start_ns=start,end_ns=end,channel=ch,lun=lun,
                            plane=plane,block=block,page=page)
        need(observed==metadata['recorded'] and len(starts)==len(ends)==len(issued)==count,
             f'trace/counter discrepancy, expected {count} NAND reads, saw {len(starts)}')
        need(starts==ends and issued=={key:row['lpn'] for key,row in starts.items()}, 'unpaired service markers')
    rows=sorted(starts.values(), key=lambda r:r['request_id'])
    need(len({r['lpn'] for r in rows})==count,'one-to-one trace must contain unique mapped LPNs')
    resources=defaultdict(list)
    for row in rows:
        resources[row['channel'],row['lun']].append((row['start_ns'],row['end_ns']))
    for intervals in resources.values():
        intervals.sort()
        need(all(x[1]<=y[0] for x,y in zip(intervals,intervals[1:])), 'same-LUN service collision')
    return metadata,rows


def select(rows, samples, gpa_base, capacity, batches, seed):
    need(all(r['lpn']*4096<capacity for r in rows),'calibration outside the CMM-H GPA range')
    fixed={int(s['file_page']):int(s['gpa']) for s in samples}
    need(fixed and all(rows[i]['lpn']*4096+gpa_base==gpa for i,gpa in fixed.items()),
         'ordered trace calibration disagrees with independently sampled guest PFNs')
    rng=random.Random(seed)
    candidates=defaultdict(list)
    for i,r in enumerate(rows):
        candidates[r['channel']].append((i,r))
    tie_order=list(range(8))
    rng.shuffle(tie_order)
    for group in candidates.values():
        rng.shuffle(group)
    manifest=[]
    for batch in range(batches):
        order=sorted(tie_order,key=lambda c:len(candidates[c]),reverse=True)[:4]
        need(all(candidates[c] for c in order), 'insufficient calibrated pages across four distinct channels')
        for worker,ch in enumerate(order):
            offset,r=candidates[ch].pop()
            manifest.append(dict(batch=batch,worker=worker,buffer_offset=offset*4096,
                                 gpa=gpa_base+r['lpn']*4096,expected_value=page_value(seed,offset),
                                 **{k:r[k] for k in ('lpn','channel','lun','plane','block','page')}))
    return manifest


def write_manifest(path, rows):
    with Path(path).open('w',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=FIELDS,lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    for flag in ('trace','placement','output'):
        p.add_argument('--'+flag,type=Path,required=True)
    p.add_argument('--pages',type=int,required=True)
    p.add_argument('--gpa-base',type=lambda s:int(s,0),required=True)
    p.add_argument('--batches',type=int,default=4096)
    p.add_argument('--seed',type=int,default=42)
    p.add_argument('--diagnostic-only',action='store_true')
    a=p.parse_args()
    _,rows=service_reads(a.trace,a.pages,not a.diagnostic_only)
    manifest=select(rows,json.loads(a.placement.read_text())['pfn_samples'],a.gpa_base,96<<30,a.batches,a.seed)
    write_manifest(a.output,manifest)


if __name__=='__main__':
    main()
