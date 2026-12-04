"""Validate paired guest timings and device NAND service overlaps."""
import argparse
import csv
import json
from pathlib import Path
import statistics

from evidence import need,save
from prepare_manifest import service_reads


def read_csv(path):
    with Path(path).open() as stream:
        return list(csv.DictReader(stream))


def table(path, rows):
    with Path(path).open('w',newline='') as stream:
        writer=csv.DictWriter(stream,rows[0].keys(),lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def percentile(data, fraction):
    s=sorted(data)
    need(bool(s),'empty sample')
    i=(len(s)-1)*fraction
    lo=int(i)
    return s[lo]+(s[min(lo+1,len(s)-1)]-s[lo])*(i-lo)


def overlap(intervals):
    intervals=sorted(intervals)
    need(bool(intervals),'no service intervals')
    start,end=intervals[0]; busy=total=0
    for a,b in intervals:
        need(b>a,'invalid service interval')
        total+=b-a
        if a>end:
            busy+=end-start
            start,end=a,b
        else:
            end=max(end,b)
    busy+=end-start
    return total,busy


def validate_guest(unit, manifest, mode, cpu_list, repeat):
    batches=read_csv(unit/'batch_times.csv'); workers=read_csv(unit/'worker_times.csv')
    need(len(workers)==4*len(batches)==len(manifest),'guest did not finish all expected batches')
    rows=[]
    for i,b in enumerate(batches):
        release,last,seen,duration=(int(b[k]) for k in ('release_ns','last_end_ns','observed_done_ns','batch_ns'))
        need(b['run_id']==unit.name and b['mode']==mode and int(b['repeat'])==repeat and int(b['batch'])==i,
             'guest batch label mismatch')
        need(0<release<=last<=seen and duration==last-release,'guest batch timing inconsistent')
        timed=[]
        for w in range(4):
            a,t=workers[4*i+w],manifest[4*i+w]
            need(int(a['worker'])==w and int(a['batch'])==i and a['mode']==mode and a['run_id']==unit.name
                 and int(a['repeat'])==repeat and int(a['cpu'])==cpu_list[w]
                 and int(a['buffer_page'])*4096==t['buffer_offset'] and int(a['value'])==t['expected_value'],
                 'worker read location, CPU, value or identity differs')
            begin,end=int(a['begin_ns']),int(a['end_ns'])
            need(release<=begin<=end<=last,'worker outside guest batch interval')
            timed.append((begin,end))
        begins=[a for a,_ in timed]
        need(last==max(b for _,b in timed),'missing final worker timestamp')
        if mode=='seq':
            need(all(a[1]<=b[0] for a,b in zip(timed,timed[1:])), 'guest serial reads overlap')
        rows.append(dict(batch=i,batch_ns=duration,worker_span_ns=last-min(begins),
                         issue_skew_ns=max(begins)-min(begins),controller_ns=seen-release,
                         average_worker_ns=statistics.mean(end-begin for begin,end in timed)))
    return rows


def validate_device(unit, manifest, mode, require_ppa):
    metadata,rows=service_reads(unit/'nand_trace.csv',len(manifest),require_ppa)
    mapping={r['lpn']:r for r in rows}
    need(set(mapping)=={p['lpn'] for p in manifest},'NAND trace did not read the planned mapped pages')
    enriched=[]
    for p in manifest:
        r=mapping[p['lpn']]
        for k in ('channel','lun','plane','block','page'):
            need(p[k]==r[k],'physical mapping changed from calibration')
        enriched.append(dict(batch=p['batch'],worker=p['worker'],**r))
    total,busy=overlap([(r['start_ns'],r['end_ns']) for r in rows])
    factor=total/busy
    need(total==busy if mode=='seq' else 1<factor<=4,'unexpected ON/OFF NAND overlap')
    table(unit/'service_intervals.csv',enriched)
    spans=[]
    for i in range(len(manifest)//4):
        data=enriched[4*i:4*i+4]
        need(len({(r['channel'],r['lun']) for r in data})==4,'batch did not use four distinct LUNs')
        spans.append(max(r['end_ns'] for r in data)-min(r['start_ns'] for r in data))
    return dict(mapped_reads=len(rows),service_total_ns=total, service_busy_ns=busy,service_overlap=factor,
                mean_service_span_us=statistics.mean(spans)/1000,trace_metadata=metadata)


def aggregate(root):
    runs=[]
    batch_samples={'seq': [],'par': []}
    for repeat in range(1,6):
        for mode in ('seq','par'):
            unit=root/'raw'/f'r{repeat}-{mode}'
            data=json.loads((unit/'validation.json').read_text())
            need(data['status']=='PASS' and data['batch_count']==4096 and data['mapped_reads']==16384,
                 'each primary run must pass all 4096 batches and 16384 reads')
            runs.append({k:v for k,v in data.items() if not isinstance(v,(dict,list))})
            batch_samples[mode].extend(int(r['batch_ns'])/1000 for r in read_csv(unit/'batch_times.csv'))
    processed=root/'processed'
    processed.mkdir(exist_ok=True)
    table(processed/'runs.csv',runs)
    seq,par=runs[::2],runs[1::2]
    pair_rows=[dict(repeat=i+1,seq_batch_us=x['mean_batch_us'],par_batch_us=y['mean_batch_us'],
                    reduction_percent=100*(1-y['mean_batch_us']/x['mean_batch_us']),
                    seq_service_overlap=x['service_overlap'],par_service_overlap=y['service_overlap'])
               for i,(x,y) in enumerate(zip(seq,par))]
    table(processed/'pairs.csv',pair_rows)
    totals=[]
    for mode,group in [('seq',seq),('par',par)]:
        samples=batch_samples[mode]
        metrics=[r['mean_batch_us'] for r in group]
        c=[r['service_overlap'] for r in group]
        dram=json.loads((root/'raw'/f'dram-{mode}'/'validation.json').read_text())
        trace_off=json.loads((root/'raw'/f'traceoff-{mode}'/'validation.json').read_text())
        trace_on=json.loads((root/'raw'/f'smoke-{mode}'/'validation.json').read_text())
        totals.append(dict(mode=mode,repeats=len(group),batches_per_run=4096,
                           mean_batch_us=statistics.mean(metrics),sd_batch_us=statistics.stdev(metrics),
                           pooled_p50_us=percentile(samples,.5),pooled_p95_us=percentile(samples,.95),
                           pooled_p99_us=percentile(samples,.99),mean_service_overlap=statistics.mean(c),
                           sd_service_overlap=statistics.stdev(c),pooled_service_overlap=
                           sum(r['service_total_ns'] for r in group)/sum(r['service_busy_ns'] for r in group),
                           mean_service_span_us=statistics.mean(r['mean_service_span_us'] for r in group),
                           demand_reads_per_run=16384,prefetch_reads_per_run=0,
                           mean_skew_us=statistics.mean(r['mean_skew_us'] for r in group),
                           mean_worker_span_us=statistics.mean(r['mean_worker_span_us'] for r in group),
                           mean_controller_us=statistics.mean(r['mean_controller_us'] for r in group),
                           dram_control_batch_us=dram['mean_batch_us'],smoke_trace_on_batch_us=trace_on['mean_batch_us'],
                           smoke_trace_off_batch_us=trace_off['mean_batch_us']))
    reduction=100*(1-totals[1]['mean_batch_us']/totals[0]['mean_batch_us'])
    totals[0]['reduction_vs_seq_percent']=0
    totals[1]['reduction_vs_seq_percent']=reduction
    table(processed/'summary.csv',totals)
    status={'full_ppa_verified':all(r['full_ppa_verified'] for r in runs), 'runs':len(runs),
            'reduction_percent':reduction}
    save(processed/'verification.json',status)
    return totals,status


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('root',type=Path)
    a=p.parse_args()
    _, verification=aggregate(a.root)
    print(json.dumps(verification))


if __name__=='__main__':
    main()
