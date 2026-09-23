# CMM-H system-ram DiskANN experiment runner

This branch keeps the original user implementation model: the disk-index file
is copied into memory allocated from the guest's CPU-less CMM-H NUMA node and
search traverses node records with CPU loads. It does not use the DevDAX reader.

## Build identity

The backend is a compile-time choice and the CLI requires the same backend
again at runtime. This prevents an SSD binary from being used accidentally.

```bash
cmake -S . -B /tmp/diskann-cmmh-build \
  -DCMAKE_BUILD_TYPE=Release \
  -DDISKANN_CMMH_SYSTEM_RAM=ON \
  -DUNIT_TEST=OFF
cmake --build /tmp/diskann-cmmh-build --target search_disk_index -j2
```

Every run prints the source commit, tracked-dirty state, compiler, compiled
backend, build date, and complete CMM-H runtime mode. The formal baseline is:

- `--storage_backend cmmh`
- explicit `--cmmh_numa_node 1` after verifying the guest topology
- `--cmmh_zero_copy true`
- `--cmmh_cpu_prefetch false` (this is CPU software prefetch, not Cylon Next-N)
- zero DiskANN node cache
- Cylon Next-N prefetch 0
- one pass per cell at each `L` in `50,100,150,200,250,300,350,400`, with
  `K=10`, `W=4`, and `T=8`
- unlimited search I/O (`UINT32_MAX`) and no reorder-data pass

## BigANN360M capacity

The unchanged Cylon capacity is 103,079,215,104 B (96 GiB). A 360,000,000-node
fixed-record index has a 4,096 B header and 360,000,000 × 256 B records:

```text
disk-index/allocation bytes = 92,160,004,096 B
occupancy                   = 89.406971%
```

Use exactly `--cmmh_allocation_bytes 92160004096`. The allocation is made once
and remains alive while the Identity, Starling, and MARGO-FN files are copied
over the same virtual range. The address and PFNs therefore can be required to
remain identical without rebooting QEMU/Cylon.

The current VM also has **96 GiB of ordinary guest DRAM**, not 16 GiB. This is
separate from the 96 GiB CMM-H NUMA node. Before a formal run, record
`numactl -H`, `/proc/meminfo`, and per-node free memory and verify that ordinary
DRAM can hold DiskANN's PQ tables, query/ground-truth data, thread scratch, and
the active logical-to-physical map (360M `uint32_t` entries are 1.44 GB
decimal). Do not report the old 16 GiB value as the current blocker.

## EXP-27 eighteen-cell formal plan

The Identity-vs-Starling-vs-MARGO-FN comparison is one process containing six
consecutive blocks of three layouts (18 cells). Within a block, all three
layouts use one pinned permutation of the 10,000 BigANN query rows, the
correspondingly permuted ground truth, and the same original-row-ID sidecar.
Every block contains the same three disk-index/map pairs, and the strict
validator requires each of the six possible three-layout orders exactly once.
Cell names are exactly `b<0-5>-p<0-2>-<identity|starling|margo-fn>`. QEMU and
Cylon remain running and the same CMM-H allocation is reused for the whole
plan.

Use the exact eight-column V2 schema:

```text
CMMH_CELL_PLAN_V2
b0-p0-identity	<INDEX_PREFIX>	<IDENTITY_INDEX>	<IDENTITY_MAP>	<RESULT_ROOT>/b0-p0-identity	<BLOCK0_QUERY>	<BLOCK0_GT>	<BLOCK0_SOURCE_IDS>
b0-p1-starling	<INDEX_PREFIX>	<STARLING_INDEX>	<STARLING_MAP>	<RESULT_ROOT>/b0-p1-starling	<BLOCK0_QUERY>	<BLOCK0_GT>	<BLOCK0_SOURCE_IDS>
b0-p2-margo-fn	<INDEX_PREFIX>	<MARGO_FN_INDEX>	<MARGO_FN_MAP>	<RESULT_ROOT>/b0-p2-margo-fn	<BLOCK0_QUERY>	<BLOCK0_GT>	<BLOCK0_SOURCE_IDS>
... fifteen more rows covering the other five layout orders ...
```

The columns are cell name, PQ index prefix, disk-index file, logical-to-physical
map, result prefix, query file, ground-truth file, and query-ID sidecar. The
sidecar is exactly 10,000 packed little-endian `uint32_t` values with no header
and must be a permutation of `0..9999`. Query and GT geometry must be exactly
`10000 x 128` and `10000 x 100`. Every formal cell supplies a map, including an
exact identity map, so lookup overhead is symmetric. Result prefixes must be
unique. V1 parsing and `<identity>`/`<row-index>` sentinels remain available
only to unit tests and single-cell synthetic fixtures; the experiment runner
rejects a V1 plan. A 400M/102.4 GB legacy plan also fails the strict cell count,
allocation, node-count, and geometry checks and must never be used for EXP-27.

V2 stores query inputs per cell, so global query/GT/ID arguments are rejected:

```bash
/tmp/diskann-cmmh-build/apps/search_disk_index \
  --storage_backend cmmh \
  --cmmh_cell_plan <PLAN.tsv> \
  --cmmh_numa_node 1 \
  --cmmh_allocation_bytes 92160004096 \
  --cmmh_zero_copy true \
  --cmmh_cpu_prefetch false \
  --cmmh_wait_for_go \
  --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
  --data_type uint8 --dist_fn l2 \
  --recall_at 10 --search_list 50 100 150 200 250 300 350 400 \
  --beamwidth 4 --num_threads 8 \
  --search_io_limit 4294967295 \
  --num_nodes_to_cache 0
```

The formal V2 runner rejects any other `K`, search-list shape/value, beamwidth,
thread count, NUMA node, or search-I/O limit. It also rejects
`--use_reorder_data`; omit that flag. These checks apply only to the formal
CMM-H plan, so the SSD and synthetic single-cell paths retain their normal
runtime configurability.

## READY/GO and MEASURED/ACK gates

READY is emitted only after the index/map/query inputs are loaded, output paths
are proven absent, OpenMP is configured, and the zero-node cache path has been
skipped structurally. The CMM-H binary creates no SSD aligned-reader object,
opens no persistent source-index FD, and emits:

- `CMMH_CELL_PROVENANCE`: `warmup=0`, `node_cache=0`, input paths and row count;
- `CMMH_SOURCE_FD_HOOK`: `/proc/<pid>/fd` check and forbidden source path;
- `OMP_PINNING_HOOK`: OpenMP placement environment and per-thread status hook;
- `CMMH_BACKING`: PID, address, allocation bytes, active bytes, generation;
- `CMMH_NUMA_RESIDENCY_HOOK`: exact `/proc/<pid>/numa_maps` range and required node;
- `CMMH_PFN_DIGEST_HOOK`: exact `/proc/<pid>/pagemap` range and page size;
- `CMMH_READY cell=<name>`.

The controller must not send `GO <cell>` until it has performed all of these
fail-closed checks:

1. every active page resides on the explicitly selected CMM-H NUMA node, with
   no fallback pages;
2. the virtual address, allocation bytes, and PFN-list digest equal those of
   the first cell;
3. the staged file, partition, query, ground truth, binary, and source commit
   match their pinned SHA-256 values;
4. Cylon cache state and counters have been reset using the validated
   no-QEMU-reboot control path after staging and before measurement.

Reading PFNs may require privilege in the guest. If `/proc/<pid>/pagemap` is not
available, the experiment must pause for that privilege rather than skipping
the gate. A multi-cell plan is rejected unless `--cmmh_wait_for_go` is enabled.

After measurement, atomic result publication, and destruction of the per-cell
index object, the process emits `CMMH_MEASURED cell=<name>` and waits for exactly
`ACK <cell>`. The controller uses this interval to collect post-cell Cylon
counters plus PFN/FTL digests. The next 92.16 GB stage cannot start before the
ACK, and the last cell also requires ACK before process exit.

## Raw measurements and TSC provenance

For every measured L and cell, the runner creates three no-overwrite files:
`<result>_<L>_query_stats.csv`, `_idx_uint32.bin`, and `_dists_float.bin`. The
CSV has exactly one row per query plus a header and preserves original query ID,
raw total/I/O/CPU cycles, RDTSCP AUX endpoints/migration flag, `n_ios`, `n_hops`,
comparison/cache/read counters, and zero-copy iteration details. All three paths
must be absent before READY. Each file is written to an exclusive temporary,
`fsync`ed, geometry/row-count checked, and published with a no-replace hard
link.

The old fixed `2600 MHz` conversion is removed. RDTSCP is calibrated against
`CLOCK_MONOTONIC_RAW`; `TSC_PROVENANCE` records measured Hz, sample details,
AUX, and invariant-TSC CPUID status. A formal plan rejects non-invariant TSC,
calibration failure, and any query whose RDTSCP AUX endpoints show migration.
The outer per-query cycle interval uses `LFENCE; RDTSCP; LFENCE` at both
boundaries. Raw cycles and measured Hz remain in every CSV.

Equal start/end AUX values prove only that both endpoints ran on the same
logical CPU; they cannot exclude a pathological intermediate `A -> B -> A`
migration. Formal acceptance therefore also requires the controller to attest
the requested OpenMP placement and each worker's pinned CPU from the emitted
`OMP_PINNING_HOOK` before GO. AUX endpoint equality is an additional rejection
gate, not a substitute for that pinning evidence.

## Focused tests

No VM or large artifact is needed for the code-level tests:

```bash
scripts/run_cmmh_smoke_tests.sh

# Also exercise the formal guards through a built CMM-H executable.
CMMH_SEARCH_BINARY=/tmp/diskann-cmmh-build/apps/search_disk_index \
  scripts/run_cmmh_smoke_tests.sh
```

They verify exact EXP-20 permutation parsing and byte offsets, malformed map
rejection, same-address backing reuse, capacity failure, verification hooks,
strict 18-cell/three-layout validation with every 3! order exactly once,
exact READY/GO and MEASURED/ACK commands, exact MAIN-01 runtime controls and
rejection of every altered value, query-ID permutation checks, no-overwrite
result publication with exact geometry/rows, serialized RDTSCP advancement, and
measured TSC calibration.
