"""Run a parked four-worker workload against an independently attested Cylon VM."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import platform
import statistics

from analyze_overlap import aggregate,percentile,validate_device,validate_guest
from device_control import DEVICE_PATH,DeviceControl
from evidence import need,save
from guest import Guest,digest_file
from prepare_manifest import select,service_reads,write_manifest
from process import proc_stat,require_process
from qmp import Qmp

EXPECTED={'engine':'v2','device_mib':98304,'page_bytes':4096,'channels':8,'luns_per_channel':8,
          'nand_read_us':40,'next_n':0,'cache_mib':4915,'cache_ways':16,'cache_policy':'FIFO'}
PROPERTIES={'femu_mode':6,'devsz_mb':98304,'secsz':512,'secs_per_pg':8,'nchs':8,'luns_per_ch':8,
            'pg_rd_lat':40000,'pg_wr_lat':200000,'blk_er_lat':2000000,'bufsz_mb':4915,
            'buffer_way':4,'replacement':2,'prefetch_degree':0,'cxl_skip_ftl':0,'pgs_per_blk':256,
            'blks_per_pl':1536,'pls_per_lun':1,'multipoller_enabled':1,'cxl-stats-map-digest':False}


def read(path):
    return json.loads(Path(path).read_text())


class Host:
    def __init__(self,runtime,out):
        self.runtime=runtime.resolve(strict=True)
        self.out=out.resolve()
        self.lock=self.q=None
        try:
            stat=self.runtime.stat()
            need(stat.st_uid==os.getuid() and not stat.st_mode&0o022,'unsafe Cylon runtime directory')
            self.launch=read(self.runtime/'launch.json')
            self.pins=read(self.runtime/'pinning.json')
            self.info=read(self.runtime/'guest.json')
            self.expected=self.launch['process']
            self.pid=self.expected['pid']
            need(self.launch['schema']=='portable-cmmh-v1' and self.launch['runtime']==str(self.runtime)
                 and self.pins['pid']==self.pid and self.pins['start_ticks']==self.expected['start_ticks'],
                 'launch and thread provenance mismatch')
            path=Path(self.launch['qmp'])
            need(path.parent==self.runtime,'QMP path outside attested runtime')
            self.lock=open(self.runtime/'control.lock','r+')
            fcntl.flock(self.lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
            self.q=Qmp(path,self.expected,timeout=120,allow_initial_root=self.launch.get('initial_root',False))
            self.validate()
            need(digest_file(self.expected['exe'])==self.launch['binary_sha256'], 'attested QEMU binary changed')
            self.guest=Guest(self.launch['ssh'])
            self.verify_guest_devices()
            self.device=DeviceControl(self,self.info,EXPECTED)
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.q: self.q.close()
        if self.lock: self.lock.close()

    def validate(self):
        require_process(self.expected)
        need(self.q.command('query-name')['name']==self.launch['name'] and self.q.command('query-status')['status']=='running',
             'wrong VM name or state')
        need(int(Path('/proc/sys/kernel/tainted').read_text())==self.launch['host_taint'],'kernel taint changed')
        for tid,mask in self.pins['affinities'].items():
            start=proc_stat(Path(f'/proc/{self.pid}/task/{tid}/stat'))['start_ticks']
            need(start==self.pins['thread_start_ticks'][tid] and os.sched_getaffinity(int(tid))==set(mask),
                 f'affinity or thread identity changed for {tid}')

    def verify_guest_devices(self):
        actual=self.guest.discover(self.info)
        need(all(self.info.get(k)==v for k,v in actual.items()),'guest CMM-H attestation changed')

    def guest_privileged(self,args):
        return ['sudo','-n','--',*args] if self.launch['guest_sudo'] else args

    def remote(self,args,timeout=120):
        return self.guest.remote(args,timeout)

    def environment(self,cpu_list):
        self.validate()
        expected={**PROPERTIES,'bdev_offset':self.launch['hpa'],'hpa_base':self.launch['hpa']}
        configured={k:self.q.command('qom-get',{'path':DEVICE_PATH,'property':k}) for k in expected}
        need(configured==expected,'device geometry or timing differs from IV-B configuration')
        cpus={r['cpu-index']:r['thread-id'] for r in self.q.command('query-cpus-fast')}
        ram=self.q.command('query-memory-size-summary')
        need(len(cpus)==16 and ram['base-memory']==96<<30,'guest vCPU or ordinary DRAM count changed')
        need(self.info['cmmh_bytes']==96<<30 and self.info['cmmh_node']!=self.info['dram_node'],'wrong CMM-H capacity or node')
        node=self.info['cmmh_node']
        need(not self.remote(['cat',f'/sys/devices/system/node/node{node}/cpulist']).strip(),'CMM-H NUMA node has a CPU')
        masks=self.pins['affinities']
        ftl_pollers=[self.pins['ftl_tid'],*self.pins['poller_tids'],self.pid]
        mapping={cpu:masks[str(cpus[cpu])][0] for cpu in cpu_list}
        physical=[*mapping.values(),*(masks[str(tid)][0] for tid in ftl_pollers)]
        siblings={Path(f'/sys/devices/system/cpu/cpu{cpu}/topology/thread_siblings_list').read_text().strip()
                  for cpu in physical}
        need(len(siblings)==len(physical),'worker/control/FTL/pollers share a physical core')
        return dict(host_kernel=platform.release(),guest_kernel=self.remote(['uname','-r']).decode().strip(),
                    qemu_sha256=self.launch['binary_sha256'], guest_nodes=self.info,
                    qemu_arguments=self.expected['argv'],memory=ram,device=configured,
                    guest_to_host_cpu=mapping,ftl_and_poller_cpus={tid:masks[str(tid)] for tid in ftl_pollers})

    def placement(self,stream,info,binary,guest_dir):
        request={'pid':stream.pid,'binary':binary,'backend':'cmmh','graph':guest_dir+'/unused-no-graph',
                 'backing':{'address':info['address'],'active_bytes':int(info['bytes'])},
                 **{k:self.info[k] for k in ('cmmh_node','dram_node','cmmh_gpa_base','cmmh_bytes')}}
        command=self.guest_privileged(['/usr/bin/python3','/usr/local/libexec/iva-guest-memory.py',json.dumps(request)])
        proof=json.loads(self.remote(command))
        need('kernelpagesize_kB=4' in proof['backing_numa_line'].split(),'backing is not resident as 4 KiB pages')
        return proof

    def stats(self,unit,name):
        return self.device.window_stats(self.q,self.runtime,'v2',self.device.initial_window_tag+1,
                                        unit/name,quiesced=True)['raw']


def counters(raw, expected):
    path,pending,prefetch=raw['path'],raw['pending'],raw['prefetch']
    need(path['mapped_nand_reads']==raw['total_nand_reads']==expected, 'demand NAND count mismatch')
    need(path['skip_ftl_bypasses']==path['unmapped_read_alloc_writes']==prefetch['nand_reads']==
         pending['pending']==pending['demand_joins']==prefetch['scheduled']==prefetch['completed']==0,
         'bypass, unmapped allocation, prefetch, duplicate join or pending fill')
    need(raw['buffer_totals']['write']==[0,0], 'write touched device within measured window')


def window(host,stream,unit,expected,trace_capacity):
    name=unit.name
    need(stream.expect('PROBE_READY')['case']==name,'wrong guest READY gate')
    before=host.stats(unit,'before_clear')
    need(before['pending']['pending']==0,'outstanding CMM-H fills before reset')
    (unit/'cache_clear.json').write_bytes(host.device.clear(quiesced=True))
    zero=host.stats(unit,'counter_zero')
    counters(zero,0)
    need(zero['resident_pages']==0,'device cache was not cleared')
    traced=False
    try:
        if trace_capacity:
            save(unit/'trace_start.json',host.device.trace(host.q,'start',unit/'nand_trace.csv',trace_capacity,quiesced=True))
            traced=True
        stream.send('GO')
        need(stream.expect('PROBE_MEASURED')['case']==name,'wrong guest MEASURED gate')
        if traced:
            save(unit/'trace_stop.json',host.device.trace(host.q,'stop',quiesced=True))
            traced=False
        after=host.stats(unit,'cylon_stats')
        counters(after,expected)
        return after
    finally:
        if traced:
            host.device.trace(host.q,'stop',quiesced=True)


# The SAVE gate emits the next READY before the controller can fetch results.
# Keep that single already-authenticated record for the next run.
class Gates:
    def __init__(self,protocol):
        self.protocol=protocol
        self.ready=None

    def expect(self,name,timeout=120):
        if name=='PROBE_READY' and self.ready is not None:
            response,self.ready=self.ready,None
            return response
        return self.protocol.expect(name,timeout)

    def send(self,token): self.protocol.send(token)
    def close(self,failed): self.protocol.close(failed)


def schedule(batches,repeats):
    runs=[(f'{phase}-{mode}',mode,0,n,dram,trace) for phase,n,dram,trace in
          [('mini',4,False,True),('smoke',128,False,True),('traceoff',128,False,False),('dram',128,True,False)]
          for mode in ('seq','par')]
    for repeat in range(1,repeats+1):
        for mode in (('seq','par') if repeat%2 else ('par','seq')):
            runs.append((f'r{repeat}-{mode}',mode,repeat,batches,False,True))
    return runs


def run(a,host,environment):
    out=host.out
    raw=out/'raw';raw.mkdir()
    checksum=digest_file(a.binary)
    remote_id=f'ivb-{out.name}-{checksum[:10]}'
    guest_dir=f'/home/iva/cmmh-iv-a/results/{remote_id}'
    host.remote(['mkdir','-m','700',guest_dir])
    binary=guest_dir+'/read_overlap'
    host.guest.upload(a.binary,binary)
    host.remote(['chmod','700',binary])
    need(host.remote(['sha256sum','--',binary]).decode().split()[0]==checksum,'guest executable hash mismatch')
    save(out/'environment.json',dict(environment,guest_binary_sha256=checksum,source_revision=a.source_revision,
                                    full_ppa_required=not a.diagnostic_only))
    host.device.delay(False,quiesced=True)
    command=['numactl','--membind='+str(host.info['dram_node']),binary,'--cmmh-node',str(host.info['cmmh_node']),
             '--dram-node',str(host.info['dram_node']),'--worker-cpus',','.join(map(str,a.worker_cpus)),
             '--controller-cpu',str(a.controller_cpu),'--batches',str(a.batches),'--repeats',str(a.repeats),
             '--pages',str(a.pages),'--seed',str(a.seed),'--output',guest_dir,'--modes','seq,par']
    save(out/'command.json',command)
    protocol=host.guest.stream(command,binary,out)
    stream=Gates(protocol)
    try:
        calibration=raw/'calibration';calibration.mkdir()
        stream.ready=stream.expect('PROBE_READY',180)
        info=protocol.latest('IVB_ENV')
        need(int(info['bytes'])==a.pages*4096 and int(info['controller_cpu'])==a.controller_cpu,'guest backing or controller mismatch')
        placement=host.placement(protocol,info,binary,guest_dir)
        save(calibration/'placement.json',placement)
        window(host,stream,calibration,a.pages,max(65536,a.pages*30))
        _,reads=service_reads(calibration/'nand_trace.csv',a.pages,not a.diagnostic_only)
        manifest=select(reads,placement['pfn_samples'],host.info['cmmh_gpa_base'],host.info['cmmh_bytes'],a.batches,a.seed)
        write_manifest(out/'page_manifest.csv',manifest)
        offsets=out/'offsets.txt'
        offsets.write_text(''.join(f"{row['buffer_offset']//4096}\n" for row in manifest))
        host.guest.upload(offsets,guest_dir+'/offsets.txt')
        stream.send('SAVE')
        runs=schedule(a.batches,a.repeats)
        for index,(name,mode,repeat,count,dram,trace) in enumerate(runs):
            unit=raw/name;unit.mkdir()
            targets=manifest[:count*4]
            save(unit/'metadata.json',dict(run_id=name,mode=mode,repeat=repeat,batch_count=count,
                 manifest_sha256=digest_file(out/'page_manifest.csv'),qemu_sha256=environment['qemu_sha256'],
                 app_binary_sha256=checksum,source_revision=a.source_revision,trace_enabled=trace,
                 diagnostic_only=a.diagnostic_only))
            write_manifest(unit/'page_manifest.csv',targets)
            after=window(host,stream,unit,0 if dram else len(targets),max(65536,len(targets)*30) if trace else 0)
            next_case=runs[index+1][0] if index+1<len(runs) else None
            stream.send('SAVE')
            if next_case:
                stream.ready=stream.expect('PROBE_READY')
                need(stream.ready['case']==next_case,'wrong following guest gate')
                current=host.placement(protocol,info,binary,guest_dir)
                need(current['pfn_samples']==placement['pfn_samples'] and current['backing']==placement['backing'],
                     'retained backing placement changed')
            else:
                stream.close(False)
            for file in ('batch_times.csv','worker_times.csv'):
                host.guest.fetch(f'{guest_dir}/{name}-{file}',unit/file)
            batches=validate_guest(unit,targets,mode,a.worker_cpus,repeat)
            ns=[r['batch_ns']/1000 for r in batches]
            data=dict(run_id=name,repeat=repeat,mode=mode,batch_count=count,mean_batch_us=statistics.mean(ns),
                      p50_us=percentile(ns,.5),p95_us=percentile(ns,.95),p99_us=percentile(ns,.99),
                      mean_worker_span_us=statistics.mean(r['worker_span_ns'] for r in batches)/1000,
                      mean_skew_us=statistics.mean(r['issue_skew_ns'] for r in batches)/1000,
                      mean_controller_us=statistics.mean(r['controller_ns'] for r in batches)/1000,
                      mapped_reads=after['total_nand_reads'], full_ppa_verified=trace and not a.diagnostic_only)
            if trace:
                data.update(validate_device(unit,targets,mode,not a.diagnostic_only))
            save(unit/'validation.json',dict(status='PASS',**data))
            print(name,'PASS',f'batch {data["mean_batch_us"]:.3f} us; NAND reads {data["mapped_reads"]}',flush=True)
    except BaseException:
        stream.close(True)
        raise
    totals,validation=aggregate(out)
    save(out/'status.json',dict(status='COMPLETE' if validation['full_ppa_verified'] else 'DIAGNOSTIC_COMPLETE',**validation))
    return totals


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--runtime',type=Path,required=True)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--binary',type=Path)
    p.add_argument('--source-revision',default='unrecorded')
    p.add_argument('--worker-cpus',default='0,1,2,3')
    p.add_argument('--controller-cpu',type=int,default=4)
    p.add_argument('--pages',type=int,default=32768)
    p.add_argument('--batches',type=int,default=4096)
    p.add_argument('--repeats',type=int,default=5)
    p.add_argument('--seed',type=int,default=42)
    p.add_argument('--diagnostic-only',action='store_true')
    p.add_argument('--check',action='store_true')
    a=p.parse_args()
    a.worker_cpus=list(map(int,a.worker_cpus.split(',')))
    need(len(a.worker_cpus)==4 and len(set(a.worker_cpus+[a.controller_cpu]))==5,'five distinct guest CPUs required')
    need(a.batches==4096 and a.repeats==5 and 16384<=a.pages<=100000,'invalid final scope or calibration range')
    a.output.mkdir(parents=True,exist_ok=False)
    host=None
    try:
        host=Host(a.runtime,a.output)
        environment=host.environment(a.worker_cpus+[a.controller_cpu])
        if a.check:
            save(a.output/'environment.json',environment)
        else:
            need(a.binary and a.binary.is_file(),'require compiled guest binary')
            run(a,host,environment)
    except BaseException as error:
        save(a.output/'status.json',dict(status='INCOMPLETE',error=repr(error)))
        raise
    finally:
        if host: host.close()


if __name__=='__main__':
    main()
