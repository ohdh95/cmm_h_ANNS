"""Drive the DiskANN source snapshots through the attested Cylon V2 gates."""
import argparse
import csv
from dataclasses import dataclass
import json
import os
from pathlib import Path
from pathlib import PurePosixPath
import queue
import shlex
import statistics
import struct
import subprocess
import sys
import time

from prepare_inputs import BASELINE, LAYOUTS, PAYLOAD, digest, save

LEVELS = (300, 50, 100, 150, 200, 250, 350, 400)
GATES = {'CMMH_READY', 'CMMH_L_READY', 'CMMH_L_MEASURED', 'CMMH_MEASURED', 'IVCE_WINDOW'}


@dataclass(frozen=True)
class Dataset:
    slug: str
    label: str
    dtype: str
    nodes: int
    layout_dir: str
    orders_dir: str


BIGANN = Dataset('bigann360m','BIGANN360M','uint8',360_000_000,
                 'iv-a-deferred-layouts-2026-12-04','ivc-ive-2026-12-05-orders')
DEEP = Dataset('deep180m','DEEP180M','float',180_000_000,'deep180m-layouts-2026-12-05','deep180m-orders')
DATASETS = {dataset.slug:dataset for dataset in (BIGANN,DEEP)}


class Gate:
    def __init__(self, stream):
        self.stream = stream
        self.records = {}
        self.token = None

    def wait(self, marker, timeout, level=None, position=None):
        deadline = time.monotonic()+timeout
        while time.monotonic()<deadline:
            try:
                line = self.stream.queue.get(timeout=min(10, max(.01, deadline-time.monotonic())))
            except queue.Empty:
                continue
            if line is None:
                raise RuntimeError(f'guest exited before {marker}; see {self.stream.log.name}')
            parts = shlex.split(line) if line.startswith(('CMMH_', 'IVCE_', 'RAW_QUERY_STATS', 'QUERY_RESULT_BINS',
                                                         'PAGE_REFERENCE_TRACE')) else []
            if not parts:
                continue
            kv = dict(part.split('=', 1) for part in parts[1:] if '=' in part)
            current = parts[0]
            self.records[current] = kv
            if current not in GATES:
                continue
            if current != marker or (level is not None and int(kv['l']) != level):
                raise ValueError(f'unexpected gate {line}; waiting for {marker} L={level}')
            if position is not None and int(kv['completed']) != position:
                raise ValueError(f'unexpected window offset: {line}')
            cell = kv['cell']
            commands = {'CMMH_READY': f'GO {cell}', 'CMMH_MEASURED': f'ACK {cell}',
                        'CMMH_L_READY': f'GO_L {cell} {level}', 'CMMH_L_MEASURED': f'ACK_L {cell} {level}',
                        'IVCE_WINDOW': f'ACK_WINDOW {cell} {level} {position}'}
            self.token = commands[marker]
            return kv
        raise TimeoutError(f'guest stalled before {marker} L={level} position={position}')

    def proceed(self):
        assert self.token is not None
        self.stream.process.stdin.write(self.token+'\n')
        self.stream.process.stdin.flush()
        self.token = None


def matrix(path, rows, cols, code):
    blob = path.read_bytes()
    if len(blob) != 8+rows*cols*4 or struct.unpack_from('<II', blob) != (rows, cols):
        raise ValueError(f'mismatched result matrix {path}')
    return struct.unpack_from(f'<{rows*cols}{code}', blob, 8)


def recall(out, truth, n, dataset=BIGANN):
    ids = matrix(out/'ids.bin', n, 10, 'I')
    if not all(x < dataset.nodes for x in ids):
        raise ValueError(f'returned ID outside {dataset.label}')
    matrix(out/'distances.bin', n, 10, 'f')
    blob = truth.read_bytes()
    assert struct.unpack_from('<II', blob) == (n, 100)
    gt = struct.unpack_from(f'<{100*n}I', blob, 8)
    dists = struct.unpack_from(f'<{100*n}f', blob, 8+400*n)
    hits = 0
    for i in range(n):
        offset=i*100
        top=offset+10
        while top<offset+100 and dists[top]==dists[offset+9]:
            top+=1
        hits += len(set(ids[i*10:i*10+10]).intersection(gt[offset:top]))
    return 10*hits/n


def latency(csv_path, order_path, level):
    order = order_path.read_bytes()
    expected = struct.unpack(f'<{len(order)//4}I', order)
    with csv_path.open() as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != len(expected):
        raise ValueError(f'wrong query count in {csv_path}')
    values = []
    for i, (record, original) in enumerate(zip(rows, expected)):
        if (int(record['row_index']) != i or int(record['original_query_id']) != original
            or int(record['l']) != level or record['primary_clock'] != 'CLOCK_MONOTONIC_RAW'
            or int(record['clock_error']) or int(record['total_latency_ns']) <= 0):
            raise ValueError(f'invalid query record {i} in {csv_path}')
        values.append(int(record['total_latency_ns']))
    return values


def checks(raw, cold=False):
    path, pending, prefetch = (raw['path'], raw['pending'], raw['prefetch'])
    if (path['skip_ftl_bypasses'] or path['unmapped_read_alloc_writes'] or pending['pending']
        or pending['demand_joins'] or prefetch['nand_reads'] or prefetch['scheduled']
        or raw['buffer_totals']['write'] != [0, 0]):
        raise ValueError('measurement contained writes, bypass, prefetch, or undrained demand')
    count = path['mapped_nand_reads']
    if raw['total_nand_reads'] != count or (cold and (count or raw['resident_pages'])):
        raise ValueError('device state did not match the parked counter boundary')
    return count


def verify_backing(host, process, backing, binary, graph, cpu):
    n = host.info
    assert int(backing['pid']) == process.pid and int(backing['active_bytes']) == PAYLOAD
    assert backing['staged_path'] == graph and int(backing['generation']) == 1
    params = {'pid': process.pid, 'binary': binary, 'backend': 'cmmh', 'graph': graph,
              'backing': {'address': backing['address'], 'active_bytes': PAYLOAD},
              **{k:n[k] for k in ('cmmh_node','dram_node','cmmh_gpa_base','cmmh_bytes')}}
    command = host.guest_privileged(['/usr/bin/python3','/usr/local/libexec/iva-guest-memory.py',json.dumps(params)])
    proof = json.loads(host.remote(command, timeout=240))
    status = host.remote(['cat',f'/proc/{process.pid}/status']).decode()
    if f'Cpus_allowed_list:\t{cpu}\n' not in status:
        raise ValueError('search main thread is not pinned to the selected guest CPU')
    return proof


def args_for(host, binary, layout, order, prefix, levels, section, plan, trace_capacity, dataset, smoke_prefix):
    mount = PurePosixPath(host.info['input_mount'])
    share = mount/dataset.layout_dir
    files = mount/dataset.orders_dir/order
    pq = str(share/'diskann'/dataset.slug)
    graph = str(share/layout/f'{dataset.slug}_disk.index')
    env = ['env', 'OMP_NUM_THREADS=1', 'OMP_DYNAMIC=FALSE', 'OMP_PROC_BIND=TRUE',
           'OMP_PLACES={0},{1},{2},{3},{4},{5},{6},{7}', 'OMP_WAIT_POLICY=PASSIVE', 'MKL_NUM_THREADS=1', f'LD_LIBRARY_PATH={mount}/lib']
    if plan:
        env += [f'DISKANN_IVCE_PASS_PLAN={plan}']
    if smoke_prefix:
        env += [f'DISKANN_IVCE_SMOKE_PREFIX={smoke_prefix}']
    argv = [*env, 'numactl', '--physcpubind=0-7', f"--membind={host.info['dram_node']}", binary,
            '--data_type',dataset.dtype,'--dist_fn','l2','--storage_backend','cmmh',
            '--index_path_prefix',pq,'--disk_index_file',graph,
            '--query_file',str(files/'queries.bin'),'--gt_file',str(files/'gt.bin'),
            '--query_ids_file',str(files/'ids.bin'),'--result_path',prefix,
            '--recall_at','10','--beamwidth','4','--num_threads','1',
            '--search_list',*map(str, levels),'--num_nodes_to_cache','0',
            '--cmmh_numa_node',str(host.info['cmmh_node']),'--cmmh_allocation_bytes',str(PAYLOAD),
            '--cmmh_zero_copy','true','--cmmh_cpu_prefetch','false',
            '--cmmh_timing_policy','clock-monotonic-raw-primary-v1','--cmmh_wait_for_go']
    if layout!='diskann':
        argv += ['--layout_map_file',str(share/layout/f'{dataset.slug}_partition.bin')]
    if section=='ivd':
        argv += ['--page_reference_trace','--page_trace_max_records',str(trace_capacity)]
    else:
        argv += ['--cmmh_helper_load','false','--cmmh_helper_workers','0',
                 '--cmmh_helper_queue_depth','0','--cmmh_helper_lookahead','0']
    return argv, graph


def experiment(a, host, Stream):
    run_id = a.output.name
    dataset = DATASETS[a.dataset]
    guest_dir = '/home/iva/cmmh-iv-a/results/ivce-'+run_id
    host.remote(['mkdir','-m','700',guest_dir])
    binary = guest_dir+'/search_disk_index'
    host.guest.upload(a.binary,binary)
    host.remote(['chmod','700',binary])
    mounted = host.info['input_mount']
    host.remote(['env',f'LD_LIBRARY_PATH={mounted}/lib',binary,'--help'])
    prefix = guest_dir+'/result'
    plan = None
    cases = [(level, a.order, False, a.output/f'L{level}', prefix) for level in a.levels]
    smoke_prefix = None
    if a.retained_smoke:
        smoke_prefix = guest_dir+'/smoke'
        cases.insert(0,(300,'smoke',False,a.output/'smoke-L300',smoke_prefix))
    if a.section == 'ive':
        plan = guest_dir+'/pass-plan.txt'
        order_root = PurePosixPath(host.info['input_mount'])/dataset.orders_dir
        cases = []
        lines = []
        for order in a.orders:
            for windowed in (False, True):
                mode = 'windows' if windowed else 'timing'
                name = f'{order}-{mode}'
                run_prefix = f'{prefix}-{name}'
                files = order_root/order
                lines.append(f"{files/'queries.bin'} {files/'gt.bin'} {files/'ids.bin'} {run_prefix} {int(windowed)}")
                cases.append((300,order,windowed,a.output/name,run_prefix))
        local_plan = a.output/'pass-plan.txt'
        local_plan.write_text('\n'.join(lines)+'\n')
        host.guest.upload(local_plan,plan)
    argv, graph = args_for(host,binary,a.layout,a.order,prefix,a.levels,a.section,plan,a.trace_capacity,
                          dataset,smoke_prefix)
    save(a.output/'command.json',argv)
    environment = host.environment(list(range(8)))
    environment['host_cpu_model'] = next(
        line.split(':',1)[1].strip() for line in Path('/proc/cpuinfo').read_text().splitlines()
        if line.startswith('model name'))
    environment['search_vcpu'] = 0
    environment['search_host_cpu'] = environment['guest_to_host_cpu'][0]
    save(a.output/'environment.json',environment)
    revision = subprocess.check_output(
        ['git','-C',str(Path(__file__).resolve().parent),'rev-parse','HEAD'],text=True).strip()
    save(a.output/'binary.json',{'sha256':digest(a.binary),'section':a.section,'order':a.order,
                                'layout':a.layout,'dataset':dataset.label,'controller_revision':revision})
    status = json.loads(host.q.command('qom-get',{'path':'/machine/peripheral/femu-cxlssd',
                                                 'property':'ispass-trace'}))
    assert status['enabled'] is False
    host.device.staging_fast = True
    save(a.output/'staging-timing.json',host.device.delay(True,quiesced=True))
    stream = None
    fail = True
    try:
        stream = Stream(host.guest,argv,binary,a.output)
        gate = Gate(stream)
        gate.wait('CMMH_READY', timeout=3600)
        backing = gate.records['CMMH_BACKING']
        proof = verify_backing(host,stream,backing,binary,graph,0)
        save(a.output/'placement-before.json',proof)
        save(a.output/'search-timing.json',host.device.delay(False,quiesced=True))
        print(f'{a.layout} {a.section} {a.order} staged',flush=True)
        trace_pass = a.section=='ivd'
        if not trace_pass:
            gate.proceed()
        paired = {}
        for index,(level,order,windowed,target,run_prefix) in enumerate(cases):
            n = 120 if order=='smoke' else 10_000
            if not trace_pass:
                gate.wait('CMMH_L_READY', 120, level)
            if plan and gate.records['IVCE_PASS'] != {'index':str(index),'windowed':str(int(windowed))}:
                raise ValueError('guest did not reach the expected IV-E pass')
            order_dir = a.share/dataset.orders_dir/order
            target.mkdir()
            raw = host.stats(target,'before_clear')
            if raw['pending']['pending']:
                raise ValueError('pending operations at start of L')
            (target/'cache_clear.json').write_bytes(host.device.clear(quiesced=True))
            checks(host.stats(target,'counter_zero'),cold=True)
            gate.proceed()
            window_counts = []
            if windowed:
                for position in range(200,n+1,200):
                    gate.wait('IVCE_WINDOW', 300, level, position)
                    result = host.stats(target, f'window-{position//200:02}')
                    window_counts.append(checks(result))
                    gate.proceed()
            if trace_pass:
                gate.wait('CMMH_MEASURED', 2400)
            else:
                gate.wait('CMMH_L_MEASURED', 2400, level)
            result = host.stats(target,'cylon_stats')
            tail = checks(result)
            if windowed and tail != 0:
                raise ValueError('read occurred outside window boundaries')
            count = sum(window_counts)+tail
            if count <= 0:
                raise ValueError('expected cold device demand NAND reads')
            for key, suffix in [('queries.csv','_query_stats.csv'),('ids.bin','_idx_uint32.bin'),
                                ('distances.bin','_dists_float.bin')]:
                host.guest.fetch(f'{run_prefix}_{level}{suffix}',target/key)
            if trace_pass:
                host.guest.fetch(f'{run_prefix}_{level}_page_trace.bin',target/'page_trace.bin')
            timings=latency(target/'queries.csv',order_dir/'ids.bin',level)
            save(target/'summary.json',{'verified':True,'layout':a.layout,'section':a.section,'order':order,
                'dataset':dataset.label,
                'W':4,'L':level,'K':10,'T':1,'queries':n,'read_windows':window_counts,
                'mean_latency_ms':statistics.mean(timings)/1e6,
                'demand_nand_reads':count,'nand_reads_per_query':count/n,
                'recall_at_10_pct':recall(target,order_dir/'gt.bin',n,dataset)})
            if plan:
                result = (count,digest(target/'ids.bin'),digest(target/'distances.bin'))
                if windowed and paired[order]!=result:
                    raise ValueError(f'ungated and windowed runs disagreed on NAND count or output for {order}')
                paired[order]=result
            print(f'PASS {a.layout} {a.section} {target.name} L={level} {count/n:.2f} NAND/query',flush=True)
            if not trace_pass:
                gate.proceed()
        if not trace_pass:
            gate.wait('CMMH_MEASURED', 180)
        end=verify_backing(host,stream,gate.records['CMMH_BACKING'],binary,graph,0)
        save(a.output/'placement-after.json',end)
        if proof['pfn_samples']!=end['pfn_samples']:
            raise ValueError('CMM-H backing physical placement changed')
        gate.proceed()
        stream.close(False)
        fail=False
    finally:
        if fail:
            try:
                if stream is not None:
                    stream.close(True)
            finally:
                host.device.delay(False,quiesced=True)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for k in ('ivb-scripts','runtime','share','output','binary'):
        parser.add_argument('--'+k,type=Path,required=True)
    parser.add_argument('--layout',choices=LAYOUTS,required=True)
    parser.add_argument('--dataset',choices=DATASETS,default=BIGANN.slug)
    parser.add_argument('--section',choices=('ivc','ivd','ive','smoke'),required=True)
    parser.add_argument('--order',default=BASELINE)
    parser.add_argument('--levels',type=int,nargs='+',default=[300])
    parser.add_argument('--orders',nargs='+',default=[f'seed-{seed}' for seed in range(42,47)])
    parser.add_argument('--trace-capacity',type=int)
    parser.add_argument('--retained-smoke',action='store_true')
    a=parser.parse_args()
    from re import fullmatch
    assert fullmatch(r'(original|smoke|seed-4[2-6])',a.order)
    assert all(level in LEVELS for level in a.levels) and len(set(a.levels))==len(a.levels)
    if a.dataset==DEEP.slug and a.section not in ('ivc','smoke'):
        raise ValueError('DEEP180M uses the IV-C beam search only')
    if a.retained_smoke and (a.dataset!=DEEP.slug or a.section!='ivc' or a.order!=BASELINE
                             or a.levels[0]!=300):
        raise ValueError('retained smoke requires DEEP180M IV-C with L=300 first')
    if a.section=='ivd' and a.levels!=[300]:
        raise ValueError('IV-D requires a single L=300 logical trace')
    if a.trace_capacity is None:
        retry = {'02':2,'03':4}.get(a.output.name.rsplit('-',1)[-1],1)
        a.trace_capacity=8_000_000*retry
    if not 0<a.trace_capacity<=32_000_000:
        raise ValueError('logical trace capacity must not exceed 32 million records')
    if a.section=='ive' and (a.levels!=[300] or a.order!=BASELINE
        or any(not fullmatch(r'seed-4[2-6]',name) for name in a.orders)
        or len(set(a.orders))!=len(a.orders)):
        raise ValueError('IV-E requires the original input geometry and distinct prepared permutations at L=300')
    sys.path.insert(0,str(a.ivb_scripts))
    from guest import Stream
    from run_overlap import Host
    a.output.mkdir(parents=True,exist_ok=False)
    host=None
    try:
        host=Host(a.runtime,a.output)
        experiment(a,host,Stream)
        save(a.output/'status.json',{'state':'COMPLETE'})
    except Exception as error:
        save(a.output/'status.json',{'state':'INCOMPLETE','error':str(error)})
        raise
    finally:
        if host is not None:
            host.close()


if __name__=='__main__':
    main()
