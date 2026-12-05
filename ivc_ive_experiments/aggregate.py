"""Validate matched BIGANN runs and produce the IV-C, IV-D and IV-E figures and tables."""
import argparse
from collections import OrderedDict
import csv
import json
from pathlib import Path
import statistics
import struct
import subprocess

import numpy as np

from prepare_inputs import LAYOUTS, digest, save
from run_experiment import latency, LEVELS

LABELS = {'diskann':'DiskANN','starling':'Starling','margo':'MARGO'}
COLORS = {'diskann':'#262729','starling':'#0072b2','margo':'#d55e00'}
MARKERS = {'diskann':'o','starling':'s','margo':'^'}
ORDERS = [f'seed-{value}' for value in range(42,47)]
CAPACITY = 1_258_240
WAYS = 16
PAGE_COUNT = 22_500_000


def table(path, rows):
    if not rows:
        return
    with path.open('w',newline='') as stream:
        writer=csv.DictWriter(stream, fieldnames=list(rows[0]),lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)


def read(path):
    return json.loads(path.read_text())


def columns(path, rows):
    values = np.fromfile(path, dtype='<u4')
    assert tuple(values[:2]) == (rows,10)
    return values[2:].reshape(rows,10)


def compare(one, other, rows=10_000):
    left,right = columns(one/'ids.bin',rows),columns(other/'ids.bin',rows)
    left_dist,right_dist = columns(one/'distances.bin',rows),columns(other/'distances.bin',rows)
    if not np.array_equal(left_dist,right_dist):
        raise ValueError(f'returned distances disagree: {one} and {other}')
    changed = np.any(left!=right, axis=1)
    if not np.any(changed):
        return 0
    for row in np.flatnonzero(changed):
        positions = dict(zip(left[row],left_dist[row]))
        if any(positions.get(node_id,distance)!=distance for node_id,distance in zip(right[row],right_dist[row])):
            raise ValueError(f'returned ID changed distance in query {row}')
    return int(changed.sum())


def trace(path):
    with path.open('rb') as stream:
        header=stream.read(56)
    magic,version,head,size,page,n,count=struct.unpack('<8s6Q',header)
    if (magic,version,head,size,page,n)!=(b'DPGTRC1\x00',1,56,16,4096,10000):
        raise ValueError(f'unexpected trace format {path}')
    if path.stat().st_size != head+size*count or count <= 0:
        raise ValueError(f'missing or extra trace rows {path}')
    records=np.memmap(path,mode='r',offset=head,dtype=[('query','<u4'),('node','<u4'),('page','<u8')],shape=(count,))
    q=records['query']
    if int(q[-1])!=9999 or int(q[0])!=0 or np.any(q[1:]<q[:-1]) or np.any(q[1:]>q[:-1]+1):
        raise ValueError(f'query positions are not complete and ordered {path}')
    if np.any(records['node']>=360_000_000) or np.any(records['page']<1) or np.any(records['page']>PAGE_COUNT):
        raise ValueError(f'trace contains an invalid logical reference {path}')
    return records


def cache_replay(pages, ways):
    set_count = CAPACITY//ways
    fifo, lru = {}, {}
    fifo_miss = lru_miss = 0
    for page in map(int,pages):
        key=page % set_count
        if key not in fifo:
            fifo[key]=OrderedDict()
            lru[key]=OrderedDict()
        bucket=fifo[key]
        if page not in bucket:
            fifo_miss+=1
            if len(bucket)==ways:
                bucket.popitem(last=False)
            bucket[page]=None
        bucket=lru[key]
        if page in bucket:
            bucket.move_to_end(page)
        else:
            lru_miss+=1
            if len(bucket)==ways:
                bucket.popitem(last=False)
            bucket[page]=None
    return {'FIFO':fifo_miss,'LRU':lru_miss}


def reduce(base,new):
    return 100*(1-new/base)


def ivc(selected, out, dataset='BIGANN360M'):
    rows=[]
    dirs={}
    for layout in LAYOUTS:
        for L in sorted(LEVELS):
            cohort=selected.get(f'ivc-{"anchor" if L==300 else "rest"}-{layout}')
            if cohort:
                unit=cohort/f'L{L}'
                dirs[layout,L]=unit
                r=read(unit/'summary.json')
                rows.append({k:v for k,v in r.items() if k!='read_windows'})
    keyed={(r['layout'],r['L']):r for r in rows}
    for r in rows:
        baseline=keyed.get(('diskann',r['L']))
        normalized=latency_improvement=nand_improvement=ties=None
        if baseline:
            ties=compare(dirs['diskann',r['L']],dirs[r['layout'],r['L']])
            if baseline['recall_at_10_pct']!=r['recall_at_10_pct'] and not ties:
                raise ValueError('Recall@10 disagrees for identical result IDs')
            normalized=r['demand_nand_reads']/baseline['demand_nand_reads']
            latency_improvement=reduce(baseline['mean_latency_ms'],r['mean_latency_ms'])
            nand_improvement=reduce(baseline['demand_nand_reads'],r['demand_nand_reads'])
        r.update(dataset=dataset,helper=0,next_n=0,prefetch_nand_reads=0,normalized_nand=normalized,
                 latency_reduction_pct=latency_improvement,nand_reduction_pct=nand_improvement,
                 queries_with_tied_output_difference=ties)
    table(out/'ivc-summary.csv',rows)
    return rows,dirs


def ivd(selected, out, ivc_dirs):
    rows=[]
    baseline=None
    reference=None
    for layout in LAYOUTS:
        cohort=selected.get(f'ivd-{layout}')
        if cohort is None:
            continue
        unit=cohort/'L300'
        if (layout,300) in ivc_dirs:
            compare(ivc_dirs[layout,300],unit)
        path=unit/'page_trace.bin'
        records=trace(path)
        if layout=='diskann':
            reference=records
        elif reference is not None and (len(reference)!=len(records)
            or not np.array_equal(reference['node'],records['node'])
            or not np.array_equal(reference['query'],records['query'])):
            raise ValueError(f'{layout} expanded logical-node order disagrees with DiskANN')
        _, counts=np.unique(records['page'],return_counts=True)
        unique=len(counts)
        baseline=unique if layout=='diskann' else baseline
        frequency,hist=np.unique(counts,return_counts=True)
        table(out/f'ivd-{layout}-cdf.csv',[dict(access_count=int(x),cdf=float(y))
              for x,y in zip(frequency,np.cumsum(hist)/unique)])
        for model,ways in [('fully_associative',CAPACITY),('logical_page_mod_16_way',WAYS)]:
            misses=cache_replay(records['page'],ways)
            assert unique<=min(misses.values())
            for policy,value in misses.items():
                rows.append(dict(layout=layout,trace_sha256=digest(path),queries=10_000,
                    total_refs=len(records),unique_pages=unique,normalized_unique_pages=unique/baseline if baseline else None,
                    one_touch_page_pct=100*np.count_nonzero(counts==1)/unique,
                    accesses_to_gt10_pages_pct=100*int(counts[counts>10].sum())/len(records),cache_model=model,
                    cache_pages=CAPACITY,ways=ways,policy=policy,misses=value,miss_rate_pct=100*value/len(records),
                    first_misses=unique,first_miss_share_pct=100*unique/value,
                    relative_fifo_to_lru_reduction_pct=reduce(misses['FIFO'],misses['LRU'])))
        print(f'IV-D {layout} {len(records)} references, {unique} unique pages',flush=True)
    table(out/'ivd-summary.csv',rows)
    return rows


def ive(root, selected, out):
    rows=[]
    ref={}
    order_root=root/'inputs/permutations'
    for layout in LAYOUTS:
        cohort=selected.get(f'ive-{layout}')
        if cohort is None:
            continue
        for order in ORDERS:
            timing=cohort/f'{order}-timing'
            counter=cohort/f'{order}-windows'
            if order in ref:
                compare(ref[order],timing)
            else:
                ref[order]=timing
            r=read(counter/'summary.json')
            base=read(timing/'summary.json')
            if r['demand_nand_reads']!=base['demand_nand_reads']:
                raise ValueError(f'window and continuous demand NAND counts disagree for {layout} {order}')
            samples=latency(timing/'queries.csv',order_root/f'{order}.bin',300)
            counts=r['read_windows']
            if len(counts)!=50 or sum(counts)!=r['demand_nand_reads']:
                raise ValueError(f'wrong IV-E windows for {layout} {order}')
            for window,count in enumerate(counts,1):
                start=(window-1)*200
                rows.append(dict(layout=layout,order=order,window=window,first_query=start+1,
                    last_query=start+200,n_queries=200,mean_latency_ms=statistics.mean(samples[start:start+200])/1e6,
                    demand_reads_total=count,demand_reads_per_query=count/200))
    table(out/'ive-window-stats.csv',rows)
    summary=[]
    per_order=[]
    metrics=('mean_latency_ms','demand_reads_per_query')
    for layout in LAYOUTS:
        group=[r for r in rows if r['layout']==layout]
        if not group:
            continue
        for w in range(1,51):
            subset=[r for r in group if r['window']==w]
            if len(subset)!=5:
                raise ValueError('each IV-E window requires five independent permutations')
            r=dict(layout=layout,window=w,query_position=w*200)
            for m in metrics:
                items=[p[m] for p in subset]
                r.update({f'{m}_mean':statistics.mean(items),f'{m}_min':min(items),f'{m}_max':max(items)})
            summary.append(r)
        for order in ORDERS:
            block=[r for r in group if r['order']==order]
            per_order.append(dict(layout=layout,order=order,**{
                f'{m}_reduction_pct':reduce(block[0][m],block[-1][m]) for m in metrics}))
    table(out/'ive-window-summary.csv',summary)
    table(out/'ive-order-reductions.csv',per_order)
    return rows,summary


def figures(directory, c, d, e, ivc_prefix='bigann'):
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    plt.rcParams.update({'font.size':10,'pdf.fonttype':42})
    def render(name,xlabel,ylabel,series,log=False):
        fig,axs=plt.subplots(figsize=(4.1,2.65),layout='constrained')
        for layout,x,y,band in series:
            axs.plot(x,y,label=LABELS[layout],color=COLORS[layout],marker=MARKERS[layout] if len(x)<15 else None)
            if band is not None:
                axs.fill_between(x,*band,color=COLORS[layout],alpha=.15,linewidth=0)
        if log:
            axs.set_xscale('log')
        axs.set(xlabel=xlabel,ylabel=ylabel)
        axs.legend(frameon=False)
        axs.grid(alpha=.19)
        fig.savefig(directory/f'{name}.pdf')
        plt.close(fig)
    if c:
        for name,x,y,sx,sy in [
            (f'{ivc_prefix}_latency','Mean search latency (ms)','Recall@10 (%)','mean_latency_ms','recall_at_10_pct'),
            (f'{ivc_prefix}_nand','Search list size L','Normalized NAND reads per query','L','normalized_nand')]:
            data=[]
            for layout in LAYOUTS:
                rows=[r for r in c if r['layout']==layout and r[sy] is not None]
                if rows:
                    data.append((layout,[r[sx] for r in rows],[r[sy] for r in rows],None))
            if data:
                render(name,x,y,data)
    if d:
        data=[]
        for layout in LAYOUTS:
            file=directory.parent/f'ivd-{layout}-cdf.csv'
            if file.exists():
                points=np.genfromtxt(file,names=True,delimiter=',')
                data.append((layout,points['access_count'],points['cdf'],None))
        render('access_count','Reference count per visited page','CDF',data,True)
    if e:
        for name,metric,label in [('query_progress_latency','mean_latency_ms','Mean search latency (ms)'),
                                  ('query_progress_nand','demand_reads_per_query','Demand NAND reads per query')]:
            data=[]
            for layout in LAYOUTS:
                rows=[r for r in e if r['layout']==layout]
                if rows:
                    data.append((layout,[r['query_position'] for r in rows],[r[metric+'_mean'] for r in rows],
                                 [[r[f'{metric}_{field}'] for r in rows] for field in ('min','max')]))
            render(name,'Queries completed',label,data)


def paper(out,c,d,e):
    report=['# BIGANN360M Cylon+ 재측정','',
        'IV-C는 W=4, T=1, K=10의 각 검색 조건에서 원본 순서 10,000건을 사용했다.',
        'IV-D는 같은 쿼리의 논리 페이지 트레이스를 재생했다. 원본 캐시 시뮬레이터를 확보하지 못해 전체 연관 모델과 논리 페이지 modulo 기반 16-way 모델을 기록했다.',
        'IV-E는 다섯 순열마다 연속 패스의 지연과 200-query 경계에서 수집한 별도 카운터 패스를 사용했다. '
        '두 패스의 읽기 총량과 검색 결과를 교차 검증했다. 레이아웃별 인덱스와 PQ는 순열 사이에 유지했다.','']
    old_new=[]
    def numbers(metric,scope,previous,current):
        if current is None:
            return
        old_new.append(dict(metric=metric,scope=scope,old_value=previous,new_value=current,
                            change=current-previous,old_source='original paper values listed in experiment plan'))
        report.append(f'- {scope} {metric} {current:.3f} (기존 {previous:.3f})')
    for layout,lold,nold in [('starling',22.66,24.17),('margo',22.60,23.53)]:
        row=next((r for r in c if r['layout']==layout and r['L']==300),None)
        if row:
            numbers('latency reduction (%)',f'IV-C L=300 {layout}',lold,row['latency_reduction_pct'])
            numbers('NAND reduction (%)',f'IV-C L=300 {layout}',nold,row['nand_reduction_pct'])
    for layout,u,o,f,l,el,en in [
        ('diskann',1,91.57,90.54,90.37,7.87,7.67),
        ('starling',.769,75.44,68.65,68.52,9.34,8.78),
        ('margo',.775,75.29,69.23,69.11,9.04,8.69)]:
        rows=[r for r in d if r['layout']==layout and r['cache_model']=='fully_associative']
        if rows:
            numbers('normalized unique pages',f'IV-D {layout}',u,rows[0]['normalized_unique_pages'])
            numbers('one-touch pages (%)',f'IV-D {layout}',o,rows[0]['one_touch_page_pct'])
            for old,r in zip((f,l),rows):
                numbers(f"{r['policy']} miss rate (%)",f'IV-D {layout} full associativity',old,r['miss_rate_pct'])
        windows=[r for r in e if r['layout']==layout]
        if windows:
            for m,old in [('mean_latency_ms_mean',el),('demand_reads_per_query_mean',en)]:
                numbers(f'{m} first/last reduction (%)',f'IV-E {layout}',old,reduce(windows[0][m],windows[-1][m]))
    report.append('')
    (out/'paper-numbers.md').write_text('\n'.join(report))
    table(out/'old-vs-new.csv',old_new)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root',type=Path,required=True)
    a=parser.parse_args()
    out=a.root/'results'
    out.mkdir(exist_ok=True)
    figure=out/'figures'
    figure.mkdir(exist_ok=True)
    selected={k:Path(v) for k,v in read(a.root/'selected-runs.json').items()}
    errors={}
    try:
        c,dirs=ivc(selected,out)
    except (OSError,ValueError,AssertionError) as error:
        c,dirs=[],{}
        errors['ivc']=str(error)
    try:
        d=ivd(selected,out,dirs)
    except (OSError,ValueError,AssertionError) as error:
        d=[]
        errors['ivd']=str(error)
    try:
        erows,e=ive(a.root,selected,out)
    except (OSError,ValueError,AssertionError) as error:
        erows,e=[],[]
        errors['ive']=str(error)
    figures(figure,c,d,e)
    paper(out,c,d,e)
    complete=not errors and (len(c),len(d),len(erows),len(e))==(24,12,750,150)
    save(out/'verification.json',dict(complete=complete,ivc_conditions=len(c),ivd_traces=len(d)//4,
                                      ive_windows=len(erows),ive_window_summary=len(e),errors=errors))
    archive=a.root/'bigann360m-ivc-ive-raw.tar.gz'
    temporary=archive.with_suffix('.gz.part')
    subprocess.run(['tar','-I','pigz -p 4 -4','-cf',str(temporary.absolute()),
                    'runs','inputs','results','logs','selected-runs.json'],cwd=a.root,check=True)
    temporary.replace(archive)
    archive.with_suffix('.gz.sha256').write_text(f'{digest(archive)}  {archive.name}\n')
    if not complete:
        raise SystemExit(1)


if __name__=='__main__':
    main()
