"""Prepare paired BIGANN query/GT files and record immutable index provenance."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess

LAYOUTS = ('diskann', 'starling', 'margo')
PREFIX = 'bigann360m'
PAYLOAD = 92_160_004_096
BASELINE = 'original'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + '\n')


def create_orders(shared, inputs, destination):
    query = (shared / 'query.public.10K.u8bin').read_bytes()
    gt = (shared / 'bigann360m-gt.bin').read_bytes()
    n, dims = struct.unpack_from('<II', query)
    assert (n, dims) == (10_000, 128) and len(query) == 8+n*dims
    assert struct.unpack_from('<II', gt) == (n, 100) and len(gt) == 8+8*n*100
    destination.mkdir(parents=True, exist_ok=True)
    orders = {BASELINE: list(range(n)), 'smoke': list(range(120))}
    import numpy as np
    for seed in range(42, 47):
        orders[f'seed-{seed}'] = np.random.default_rng(seed).permutation(n).tolist()
    for name, ids in orders.items():
        folder = destination / name
        folder.mkdir(exist_ok=True)
        assert len(set(ids)) == len(ids) and all(0 <= i < n for i in ids)
        (folder / 'ids.bin').write_bytes(struct.pack(f'<{len(ids)}I', *ids))
        (folder / 'queries.bin').write_bytes(struct.pack('<II', len(ids), dims)
            + b''.join(query[8+i*dims:8+(i+1)*dims] for i in ids))
        width = 400
        (folder / 'gt.bin').write_bytes(struct.pack('<II', len(ids), 100)
            + b''.join(gt[8+width*i:8+width*(i+1)] for i in ids)
            + b''.join(gt[8+width*n+width*i:8+width*n+width*(i+1)] for i in ids))
    assert (destination / BASELINE / 'queries.bin').read_bytes() == query
    assert (destination / BASELINE / 'gt.bin').read_bytes() == gt
    save(inputs / 'query_orders.json', {name: {
        'queries': len(ids), 'seed': int(name[5:]) if name.startswith('seed-') else None,
        'sha256': {p.name: digest(p) for p in (destination / name).iterdir()}
    } for name, ids in orders.items()})


def check_graphs(shared, origin, verifier, inputs):
    paths = []
    pq_reference = {}
    for layout in LAYOUTS:
        parent = shared / layout
        for suffix in ('_disk.index', '_pq_compressed.bin', '_pq_pivots.bin'):
            file = parent / (PREFIX+suffix)
            assert file.samefile(origin / layout / file.name)
            if suffix.startswith('_pq_'):
                if layout == 'diskann':
                    pq_reference[suffix] = file
                    paths.append(file)
                else:
                    assert file.samefile(pq_reference[suffix])
            else:
                with file.open('rb') as stream:
                    rows, dims, medoid, size, per_page = struct.unpack_from('<5Q', stream.read(72), 8)
                assert file.stat().st_size == PAYLOAD and (rows, dims, size, per_page) == (360_000_000, 128, 256, 16)
                assert 0 <= medoid < rows
                paths.append(file)
        if layout != 'diskann':
            partition = parent / (PREFIX+'_partition.bin')
            with partition.open('rb') as stream:
                assert struct.unpack('<3Q', stream.read(24)) == (16, 22_500_000, 360_000_000)
            assert partition.stat().st_size == 2_970_000_024
            assert partition.samefile(origin / layout / partition.name)
            paths.append(partition)
    identity = origin / 'diskann' / (PREFIX+'_disk.index')
    for layout in ('starling', 'margo'):
        folder = origin / layout
        result = subprocess.run([str(verifier), "360000000", str(identity),
            str(folder / (PREFIX+"_partition.bin")), str(folder / (PREFIX+"_disk.index"))],
            check=True, text=True, capture_output=True)
        print(layout, result.stdout.strip(), flush=True)
    paths += [shared / name for name in ('query.public.10K.u8bin', 'bigann360m-gt.bin')]
    manifest = {}
    for file in paths:
        before = file.stat()
        checksum = digest(file)
        after = file.stat()
        assert (before.st_size, before.st_mtime_ns, before.st_ino) == (after.st_size, after.st_mtime_ns, after.st_ino)
        manifest[str(file.relative_to(shared))] = {'bytes': after.st_size, 'sha256': checksum}
        print(checksum, file.relative_to(shared), flush=True)
    save(inputs / 'input_manifest.json', {
        'dataset': 'BIGANN360M', 'source': json.loads((origin / 'manifest.json').read_text()),
        'layout_record_equality_verified': True, 'files': manifest})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--share', type=Path, required=True)
    parser.add_argument('--inputs', type=Path, required=True)
    parser.add_argument('--origin', type=Path)
    parser.add_argument('--verifier', type=Path)
    args = parser.parse_args()
    args.inputs.mkdir(parents=True, exist_ok=True)
    shared = args.share / 'iv-a-deferred-layouts-2026-12-04'
    create_orders(shared, args.inputs, args.share / 'ivc-ive-2026-12-05-orders')
    if args.verifier:
        check_graphs(shared, args.origin, args.verifier, args.inputs)


if __name__ == '__main__':
    main()
