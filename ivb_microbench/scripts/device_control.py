"""Quiesced Cylon V2 control through its guest CXL mailbox and QOM."""
import hashlib
import json
import os
from pathlib import Path
import re
import stat

from evidence import save

DEVICE_PATH = '/machine/peripheral/femu-cxlssd'
HEADER = re.compile(r'NAND size: (\d+) MB, Buffer size: (\d+) MB, eviction: ([A-Za-z0-9_-]+), '
                    r'prefetch: (\d+), way: (\d+), == (\d+) ==')
FIELD_SETS = (
    ('CXL path: ', 'path', 'mmio_read_callbacks skip_ftl_bypasses mapped_nand_reads '
                           'unmapped_read_alloc_writes modeled_nand_wait_ns'),
    ('CXL pending fill: ', 'pending', 'demand_joins completions inflight_peak pending'),
    ('CXL Next-N async: ', 'prefetch', 'scheduled completed nand_reads modeled_nand_wait_ns demand_joins'),
    ('CXL Next-N skips: ', 'skips', 'resident inflight invalid unmapped inflight_cap slot_reservation'),
    ('CXL TLB batch: ', 'tlb_accounting', 'pages flushes windows'),
)
MAX_LOG_DELTA = 2 * 1024 * 1024


def parse_window(text, tag, expected):
    lines = text.splitlines()
    if not text.endswith('\n') or len(lines) != 12:
        raise ValueError('expected exactly one complete Cylon counter window')
    header = HEADER.fullmatch(lines[0])
    if header is None:
        raise ValueError('invalid Cylon counter header')
    nand, cache, policy, degree, ways, actual_tag = header.groups()
    geometry = {'device_mib': int(nand), 'cache_mib': int(cache), 'cache_policy': policy,
                'next_n': int(degree), 'cache_ways': int(ways)}
    if int(actual_tag) != tag or any(expected[key] != value for key, value in geometry.items()):
        raise ValueError('Cylon counter tag or geometry mismatch')
    entries = re.fullmatch(r'Entry cnt: (\d+)/(\d+)', lines[1])
    if entries is None:
        raise ValueError('invalid resident page counts')
    resident, capacity = map(int, entries.groups())
    if resident > capacity or capacity != int(cache) * (1 << 20) // expected['page_bytes']:
        raise ValueError('Cylon resident page capacity differs from its configured cache')
    patterns = (r'Buffer read: (\d+) hit/ (\d+) miss',
                r'Buffer write: (\d+) hit/ (\d+) miss',
                r'Buffer ops: (\d+) insert/ (\d+) evict')
    totals = {}
    for offset, (name, pattern) in enumerate(zip(('read', 'write', 'ops'), patterns), 2):
        result = re.fullmatch(pattern, lines[offset])
        if result is None:
            raise ValueError(f'invalid Cylon buffer {name} counts')
        totals[name] = list(map(int, result.groups()))
    victims = re.fullmatch(r'Victim LPNs \((\d+) captured, (\d+) dropped\):((?: \d+)*)', lines[5])
    if victims is None:
        raise ValueError('invalid Cylon victim list')
    victim_lpns = list(map(int, victims[3].split()))
    if len(victim_lpns) != int(victims[1]):
        raise ValueError('Cylon victim list length mismatch')
    result = {'tag': tag, 'degree': int(degree), 'resident_pages': resident,
              'capacity_pages': capacity, 'geometry': geometry, 'buffer_totals': totals,
              'victim_lpns': victim_lpns, 'victim_dropped': int(victims[2])}
    for offset, (prefix, key, fields) in enumerate(FIELD_SETS, 6):
        names = fields.split()
        pattern = re.escape(prefix) + ' '.join(re.escape(name) + r'=(\d+)' for name in names)
        match = re.fullmatch(pattern, lines[offset])
        if match is None:
            raise ValueError(f'invalid or missing Cylon {key} counters')
        result[key] = dict(zip(names, map(int, match.groups())))
    if lines[11] != 'FTL mapping digest: disabled (no mapping scan)':
        raise ValueError('Cylon counter digest must be disabled for this experiment')
    result['total_nand_reads'] = result['path']['mapped_nand_reads'] + result['prefetch']['nand_reads']
    return result


class DeviceControl:
    def __init__(self, host, guest, expected, staging_fast=False):
        self.host = host
        self.guest = guest
        self.expected = expected
        self.staging_fast = staging_fast
        self.log = host.runtime / 'cxlssd_buffer.txt'
        self.initial_window_tag = self._last_tag()
        if not re.fullmatch(r'mem\d+', guest['memdev']) or not re.fullmatch(r'/dev/nvme\d+', guest['nvme']):
            raise ValueError('invalid guest CXL/NVMe device identifiers')
        if type(guest['lsa_bytes']) is not int or guest['lsa_bytes'] < 0:
            raise ValueError('invalid guest label storage size')
        self.label_limit = min(guest['lsa_bytes'], 2**32)
        self.label_bound = 'guest_identify'
        if (self.label_limit == 0 and expected['engine'] == 'v2'
                and expected['device_mib'] == 98304 and guest['cmmh_bytes'] == 96 << 30):
            # FEMU reports the CXL backing capacity in IDENTIFY's 32-bit
            # LSA field, truncating 96 GiB to zero. GET_LSA bounds against the
            # full backing, but the experiment only needs a small tag range.
            self.label_limit = 4096
            self.label_bound = 'cylon_v2_96gib_identify_truncation'
        if self.label_limit < 2:
            raise ValueError('invalid guest label storage size')

    def _open_log(self):
        fd = os.open(self.log, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        stream = os.fdopen(fd, 'rb')
        mode = os.fstat(fd)
        if not stat.S_ISREG(mode.st_mode) or mode.st_uid != os.getuid():
            stream.close()
            raise ValueError('Cylon counter log must be a regular file owned by the controller user')
        return stream

    def _last_tag(self):
        try:
            with self._open_log() as stream:
                return max((int(entry[6]) for row in stream
                            if (entry := HEADER.fullmatch(row.decode().rstrip('\n')))), default=0)
        except FileNotFoundError:
            return 0

    def _require_quiesced(self, quiesced):
        if quiesced is not True:
            raise ValueError('Cylon controls require a parked workload')
        self.host.validate()

    def _labels(self, size, tag):
        if not 0 <= tag <= self.label_limit - size:
            raise ValueError('Cylon label offset exceeds the guest device bounds')
        cmd = self.host.guest_privileged(['/usr/bin/cxl', 'read-labels', self.guest['memdev'],
                                         f'--size={size}', f'--offset={tag}'])
        response = self.host.remote(cmd)
        if len(response) != size:
            raise ValueError('Cylon label read returned an unexpected byte count')
        return {'command': cmd, 'response_bytes': size, 'response_sha256': hashlib.sha256(response).hexdigest(),
                'label_bound': self.label_bound, 'label_limit_bytes': self.label_limit}

    def window_stats(self, q, runtime, engine, tag, output_prefix, *, quiesced=False):
        self._require_quiesced(quiesced)
        if q is not self.host.q or Path(runtime) != self.host.runtime or engine != 'v2':
            raise ValueError('Cylon counter request does not match the validated runtime')
        if tag <= self.initial_window_tag:
            raise ValueError('Cylon counter tag must be unique within the runtime')
        try:
            log = self._open_log()
        except FileNotFoundError:
            log = None
        try:
            if log is not None:
                log.seek(0, os.SEEK_END)
                before = os.fstat(log.fileno())
            receipt = self._labels(1, tag)
            with self._open_log() as current:
                if log is not None:
                    after = os.fstat(current.fileno())
                    if (after.st_dev, after.st_ino) != (before.st_dev, before.st_ino):
                        raise ValueError('Cylon counter log changed identity')
                    current.seek(before.st_size)
                data = current.read(MAX_LOG_DELTA + 1)
        finally:
            if log is not None:
                log.close()
        if len(data) > MAX_LOG_DELTA:
            raise ValueError('unexpectedly large Cylon counter window')
        raw_path = Path(str(output_prefix) + '.txt')
        with raw_path.open('xb') as stream:
            stream.write(data)
        raw = parse_window(data.decode(), tag, self.expected)
        self.initial_window_tag = tag
        save(Path(str(output_prefix) + '.json'), {'raw': raw, 'receipt': receipt})
        return {'raw': raw}

    def clear(self, *, quiesced=False):
        self._require_quiesced(quiesced)
        receipt = self._labels(2, 0)
        return (json.dumps(receipt, indent=2) + '\n').encode()

    def delay(self, fast, *, quiesced=False):
        self._require_quiesced(quiesced)
        if fast and not self.staging_fast:
            return {'timing': 'unchanged', 'detail': 'staging at normal timing'}
        self.host.verify_guest_devices()
        command = self.host.guest_privileged(['/usr/sbin/nvme', 'admin-passthru', self.guest['nvme'],
                                             '--opcode=0xef', f'--cdw10={4 if fast else 3}'])
        output = self.host.remote(command)
        return {'command': command, 'timing': 'disabled' if fast else 'normal',
                'stdout': output.decode(errors='replace')}

    def trace(self, q, action, path=None, capacity=2_000_000, *, quiesced=False):
        self._require_quiesced(quiesced)
        if q is not self.host.q or action not in ('start', 'stop'):
            raise ValueError('invalid Cylon trace request')
        properties = {'path': DEVICE_PATH, 'property': 'ispass-trace'}
        def status():
            result = json.loads(q.command('qom-get', properties))
            if (result['schema'] != 'ispass-trace-control-v1'
                    or result['clock_domain'] != 'host' or result['clock'] != 'CLOCK_MONOTONIC_RAW'
                    or type(result['enabled']) is not bool):
                raise ValueError('unexpected Cylon trace control schema')
            for key in ('epoch', 'capacity', 'attempted', 'dropped', 'clock_errors'):
                if type(result[key]) is not int or result[key] < 0:
                    raise ValueError(f'invalid Cylon trace {key}')
            return result
        before = status()
        if action == 'start':
            path = Path(path).resolve()
            if not path.is_relative_to(self.host.out.resolve()) or path.exists():
                raise ValueError('Cylon trace must write a fresh cohort output')
            if before['enabled'] or type(capacity) is not int or not 1 <= capacity <= 10_000_000:
                raise ValueError('invalid start for Cylon trace')
            value = f'start:{capacity}:{path}'
        else:
            if not before['enabled']:
                raise ValueError('Cylon trace is not active')
            value = 'stop'
        q.command('qom-set', {**properties, 'value': value})
        result = status()
        if (result['enabled'] != (action == 'start') or result['dropped'] or result['clock_errors']
                or (action == 'start' and (result['epoch'] <= before['epoch'] or result['capacity'] != capacity))
                or (action == 'stop' and result['epoch'] != before['epoch'])):
            raise ValueError('Cylon trace control transition or counters are invalid')
        return result
