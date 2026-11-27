#!/usr/bin/env python3
"""Deterministic small host-RAM tests, never a device performance measurement."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import struct
import subprocess


def matrix(rows, cols, fmt, values):
    return struct.pack('<II', rows, cols) + struct.pack('<' + fmt * len(values), *values)


def fixture(prefix, dtype, shuffled, dim=None, record=256):
    rng = random.Random(20261127)
    n, per_page = 77, 16
    dim = dim or (32 if dtype == 'float' else 128)
    if dtype == 'float':
        centers = [[rng.randrange(-90, 90) / 8.0 for _ in range(dim)] for _ in range(256)]
        fmt = 'f'
    else:
        low, high = (-100, 100) if dtype == 'int8' else (0, 200)
        centers = [[rng.randrange(low, high) for _ in range(dim)] for _ in range(256)]
        fmt = 'b' if dtype == 'int8' else 'B'
    vectors = centers[:n]
    queries = [centers[i] for i in (0, 7, 19, 31, 48, 66, 76)]
    # Include exact-distance ties and duplicate/shared neighbors.
    vectors[5] = list(vectors[4])
    centers[5] = list(centers[4])
    order = list(range(n))
    if shuffled:
        rng.shuffle(order)
    pages = [order[i:i + per_page] for i in range(0, n, per_page)]
    id2page = [0] * n
    for page, members in enumerate(pages):
        for item in members:
            id2page[item] = page
    part = struct.pack('<QQQ', per_page, len(pages), n)
    for members in pages:
        part += struct.pack('<I', len(members)) + struct.pack('<' + 'I' * len(members), *members)
    Path(str(prefix) + '_partition.bin').write_bytes(part + struct.pack('<' + 'I' * n, *id2page))
    disk = bytearray(4096 * (1 + len(pages)))
    header = matrix(9, 1, 'Q', [n, dim, 0, record, per_page, 0, 0, 0, len(disk)])
    disk[:len(header)] = header
    for p, members in enumerate(pages):
        for slot, item in enumerate(members):
            neighbors = [(item + delta) % n for delta in (1, 2, 3, 7, 13, 17, 23, 31, 43, 53, 67, 1)]
            data = struct.pack('<' + fmt * dim, *vectors[item])
            data += struct.pack('<I', len(neighbors)) + struct.pack('<' + 'I' * len(neighbors), *neighbors)
            offset = (p + 1) * 4096 + slot * record
            disk[offset:offset + len(data)] = data
    Path(str(prefix) + '_disk.index').write_bytes(disk)
    Path(str(prefix) + '_pq_compressed.bin').write_bytes(matrix(n, 1, 'B', list(range(n))))
    blocks = [matrix(256, dim, 'f', sum(centers, [])), matrix(dim, 1, 'f', [0.] * dim),
              matrix(dim, 1, 'I', list(range(dim))), matrix(2, 1, 'I', [0, dim])]
    offsets, end = [], 4096
    for block in blocks:
        offsets.append(end)
        end += len(block)
    offsets.append(end)
    header = matrix(5, 1, 'Q', offsets)
    Path(str(prefix) + '_pq_pivots.bin').write_bytes(header.ljust(4096, b'\0') + b''.join(blocks))
    query = matrix(len(queries), dim, fmt, sum(queries, []))
    Path(str(prefix) + '_query.bin').write_bytes(query)
    Path(str(prefix) + '_sample_data.bin').write_bytes(query)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    source = Path(__file__).resolve().parents[1]
    provenance = json.loads((source / 'source-provenance.json').read_text())
    assert hashlib.sha256((source / 'tests/reference_page_search.cpp').read_bytes()).hexdigest() == provenance['search_sha256']
    env = os.environ.copy()
    env.update(OMP_DYNAMIC='FALSE', OMP_NUM_THREADS='1', MKL_NUM_THREADS='1', OPENBLAS_NUM_THREADS='1')
    env.pop('LD_PRELOAD', None)
    summary = {'status': 'running', 'scope': 'Host RAM correctness; no CMM-H latency claim',
               'original_reference_source_unchanged': True, 'direct_memory_search': True,
               'parallel_beam': 'main reader 1 plus W-1 helpers', 'pipeline_compute_workers': 0,
               'query_page_copy_bytes': 0, 'cases': [], 'commands': []}
    def run(argv, label):
        argv = list(map(str, argv))
        summary['commands'].append(argv)
        with (args.output / (label + '.log')).open('w') as log:
            subprocess.run(argv, env=env, check=True, stdout=log, stderr=subprocess.STDOUT, timeout=90)
    try:
        for dtype in ('float', 'int8', 'uint8'):
            for shuffled in (False, True):
                name = dtype + ('-permuted' if shuffled else '-identity')
                prefix = args.output / name
                fixture(prefix, dtype, shuffled)
                run([args.build / 'cmmh_search_equivalence', prefix, dtype], name + '-paths')
                summary['cases'].append({'fixture': name, 'checks': 'IDs, distances, logical page batch sequence, work counters, serial and main+W-1 helpers, cache, sigma0/0.3/1, W1/2/4, L10/25, I/O limits, immutable backing, zero page copies'})
        # Non-SIMD-aligned record offsets and a vector requiring zero padding.
        prefix = args.output / 'float-tail-unaligned'
        fixture(prefix, 'float', True, dim=31, record=252)
        run([args.build / 'cmmh_search_equivalence', prefix, 'float'], 'float-tail-unaligned-paths')
        summary['cases'].append({'fixture': 'float-tail-unaligned', 'checks': 'original vector padding/alignment and zero page copies'})
        # Also validate the two executable front ends and concurrent query contexts.
        prefix = args.output / 'float-permuted'
        common = ['--data_type', 'float', '--dist_fn', 'l2', '--index_path_prefix', prefix,
                  '--disk_file_path', str(prefix) + '_disk.index', '--query_file', str(prefix) + '_query.bin',
                  '-K', 10, '-L', 10, 25, '-W', 4, '-T', 2, '--use_ratio', 0.3]
        run([args.build / 'page_search_ssd_reference', *common, '--result_path', args.output / 'ref'], 'cli-reference')
        # The current CPU's node may not be in this process's memory-node mask.
        import ctypes
        libnuma = ctypes.CDLL('libnuma.so.1')
        mask = ctypes.c_void_p.in_dll(libnuma, 'numa_all_nodes_ptr')
        libnuma.numa_bitmask_isbitset.argtypes = [ctypes.c_void_p, ctypes.c_uint]
        node = next(i for i in range(libnuma.numa_max_node() + 1)
                    if libnuma.numa_bitmask_isbitset(mask, i))
        for helpers in (None, 0, 3):
            label = 'cli-auto' if helpers is None else f'cli-h{helpers}'
            stem = args.output / label
            helper_args = [] if helpers is None else ['--cmmh_beam_workers', helpers]
            run([args.build / 'page_search', *common, '--cmmh_numa_node', node,
                 *helper_args, '--result_path', stem], label)
            expected = 3 if helpers is None else helpers
            assert f'CMMH_PAGE_PIPELINE helpers={expected} main_beam_reader=1' in (args.output / (label + '.log')).read_text()
            for L in (10, 25):
                for suffix in ('idx_uint32.bin', 'dists_float.bin'):
                    assert Path(f'{stem}_{L}_{suffix}').read_bytes() == (args.output / f'ref_{L}_{suffix}').read_bytes()
        for invalid in (1, 4, -2):
            argv = list(map(str, [args.build / 'page_search', *common, '--cmmh_numa_node', node,
                                 '--cmmh_beam_workers', invalid, '--result_path', args.output / 'invalid']))
            summary['commands'].append(argv)
            completed = subprocess.run(argv, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)
            (args.output / f'cli-invalid-h{invalid}.log').write_bytes(completed.stdout)
            assert completed.returncode != 0
            assert b'CMMH_PAGE_PIPELINE' not in completed.stdout
        summary['cli_multithread_exact'] = True
        run([args.build / 'cmmh_pipeline_overlap', prefix], 'actual-pipeline-overlap')
        summary['actual_search_loop_overlap'] = True
        import re
        summary['exact_search_comparisons'] = sum(
            int(cases) for log in args.output.glob('*-paths.log')
            for helpers, cases in re.findall(r'EQUIVALENT width=\d+ helpers=(-?\d+) cases=(\d+)', log.read_text())
            if int(helpers) >= 0)
        summary['status'] = 'PASS'
    except BaseException as error:
        summary.update(status='FAIL', error=repr(error))
        raise
    finally:
        (args.output / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print('PASS original/CMM-H search equivalence:', args.output / 'summary.json')


if __name__ == '__main__':
    main()
