"""Linux process identity and CPU accounting."""
import os
from pathlib import Path


def proc_stat(path):
    text = path.read_text()
    fields = text.rsplit(')', 1)[1].split()
    return {
        'name': text[text.index('(') + 1:text.rindex(')')],
        'user_ticks': int(fields[11]),
        'system_ticks': int(fields[12]),
        'start_ticks': int(fields[19]),
    }


def boot_id():
    return Path('/proc/sys/kernel/random/boot_id').read_text().strip()


def identity(pid):
    proc = Path('/proc') / str(pid)
    started = proc_stat(proc / 'stat')['start_ticks']
    result = {
        'pid': pid,
        'start_ticks': started,
        'uid': proc.stat().st_uid,
        'exe': os.readlink(proc / 'exe'),
        'argv': [os.fsdecode(arg) for arg in (proc / 'cmdline').read_bytes().split(b'\0')[:-1]],
        'boot_id': boot_id(),
    }
    if proc_stat(proc / 'stat')['start_ticks'] != started:
        raise ValueError('process changed during identity inspection')
    return result


def require_process(expected):
    if expected['uid'] != os.getuid() or os.getuid() == 0:
        raise ValueError('Cylon QEMU must be owned by the current ordinary user')
    if identity(expected['pid']) != expected:
        raise ValueError('QEMU process identity changed')


def snapshot(pid):
    root = Path('/proc') / str(pid)
    start_ticks = proc_stat(root / 'stat')['start_ticks']
    threads = {}
    for task in sorted((root / 'task').iterdir(), key=lambda path: int(path.name)):
        try:
            stat = proc_stat(task / 'stat')
            schedstat = (task / 'schedstat').read_text().split()
            stat.update(runtime_ns=int(schedstat[0]), runqueue_ns=int(schedstat[1]))
            if proc_stat(task / 'stat')['start_ticks'] == stat['start_ticks']:
                threads[task.name] = stat
        except FileNotFoundError:
            continue
    if proc_stat(root / 'stat')['start_ticks'] != start_ticks:
        raise ValueError('process changed during CPU snapshot')
    return {'pid': pid, 'start_ticks': start_ticks, 'boot_id': boot_id(),
            'clock_ticks_per_second': os.sysconf('SC_CLK_TCK'), 'threads': threads}


def compare(before, after):
    keys = ('pid', 'start_ticks', 'boot_id', 'clock_ticks_per_second')
    if any(before[key] != after[key] for key in keys):
        raise ValueError('CPU snapshots refer to different processes')
    old_threads = before['threads']
    new_threads = after['threads']
    elapsed = {}
    reused = []
    for tid in sorted(old_threads.keys() & new_threads.keys(), key=int):
        old, new = old_threads[tid], new_threads[tid]
        if old['start_ticks'] != new['start_ticks']:
            reused.append(tid)
            continue
        counters = ('user_ticks', 'system_ticks', 'runtime_ns', 'runqueue_ns')
        delta = {key: new[key] - old[key] for key in counters}
        if any(value < 0 for value in delta.values()):
            raise ValueError(f'CPU counter decreased for TID {tid}')
        hz = before['clock_ticks_per_second']
        elapsed[tid] = {**delta, 'name': new['name'],
                        'user_seconds': delta['user_ticks'] / hz,
                        'system_seconds': delta['system_ticks'] / hz}
    return {'threads': elapsed, 'exited_tids': sorted(old_threads.keys() - new_threads.keys(), key=int),
            'new_tids': sorted(new_threads.keys() - old_threads.keys(), key=int), 'reused_tids': reused}
