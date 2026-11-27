# Starling page-search pipeline with direct CMM-H loads

Branch: `page-search` in `ohdh95/cmm_h_ANNS`.
This standalone target keeps Starling's page-search ordering and pipeline,
using direct CMM-H loads with the main reader plus W-1 helpers.
**CMM-H page-search queries do not copy 4KiB pages into DRAM and do not call
`submit_reqs()`/`get_events()`.**

## Execution and threads

The search follows the original Starling page selection, candidate insertion,
visited-before-PQ filtering, sigma selection, cache processing, seed processing,
and termination order. The CMM-H branch of `src/page_search.cpp` performs:

1. `prepare_beam()`: start W-1 fixed helpers for pages 1..W-1, then load
   page 0 on the calling search thread. Each participating thread performs a
   `volatile uint8_t` load at the beginning of every required 64-byte cache line,
   followed by `lfence`. Each helper owns exactly one page of this beam.
   No page is copied and returning does not join the helpers.
2. On the search thread, read the preceding pages directly from their CMM-H
   addresses and compute the remaining vectors and selected neighbors.
3. `wait_beam()`: wait for current beam preparation, then process its seeds.
4. Retain the logical page IDs for the next iteration, not copies of the pages.

Helpers perform only beam memory preparation. They never calculate distances,
update search queues, expand neighbors, or run the previous-page pipeline.
There are **zero pipeline compute helpers**. W=4 uses the main reader plus
3 helpers (four readers total), W=2 uses main+1, and W=1 creates no helpers.
Short beams assign only their existing pages; the main thread still owns the
first one. The main thread can calculate previous-page work after its own load
while the other page loads remain in flight. H=0 is an explicit serial baseline:
the caller loads all pages before computation. With T>1, the W-1 helper threads
are shared across query contexts; each query caller still reads its first page.

`--cmmh_beam_workers -1` (the default) selects W-1 automatically. An explicit
nonzero value must equal W-1; W4/H4 is rejected. Historical H4 measurements used
four helper readers without the caller and must not be relabeled as this model.

Byte-addressable does not require every vector/neighbor instruction to be a
1-byte instruction: beam preparation uses explicit 1-byte loads; the search
thread uses the original typed/SIMD loads when calculating distances and reads
neighbor IDs from the backing. The graph is immutable. Original in-place
neighbor compaction is redirected to a query-local ID scratch, preserving the
same filtering order and contents without modifying CMM-H.

For standard aligned records (e.g. BIGANN128 uint8 in 256-byte records), vectors
are passed directly from CMM-H to the original comparator. If vector alignment
or zero padding does not meet that comparator's requirements, only the vector
bytes use the original aligned scratch. SQ decoding also uses its original
vector scratch. Neither case creates a page copy or a previous-page copy.
Explicitly requested node caches still hold cached data in DRAM, as in Starling.

## Original reference and validation

`tests/reference_page_search.cpp` preserves the original standalone Starling
page-search loop; its hash is pinned in
`source-provenance.json`. The `page_search_ssd_reference` executable compiles
that untouched loop. The production loop now has direct-memory branches, so
it is no longer claimed to be byte-identical to the original source.

Host-DRAM tests compare IDs, exact distances, logical page batch sequence,
comparison counts, cache hits and hops against the SSD path. They cover:

- float32 dimension32, int8/uint8 dimension128; identity/permuted layouts and partial pages;
- cache OFF/ON, ties, duplicate neighbors, sigma 0/0.3/1, W1/2/4, L10/25,
  early I/O limits, serial/main+W-1 modes, repeated queries and T2 top-10 CLI equivalence;
- a float31 fixture with unaligned 252-byte records and required zero padding;
- zero page-copy bytes during direct queries and immutable backing contents;
- exact byte-touch addresses, partial cache lines, main+3 simultaneous readers,
  one page per thread, short/empty beams, caller/helper errors and serial mode,
  bounds/lifecycle, with ASan/UBSan on the reader;
- a test-only observed search loop proving previous-page calculation occurs
  while the current beam's byte loads are held pending. The observations are
  not compiled into the production executable.

## Build

```bash
# From the repository root:
cmake -S page_search -B build/page_search -DCMAKE_BUILD_TYPE=Release
cmake --build build/page_search -j4
ctest --test-dir build/page_search --output-on-failure
```

Dependencies: original OpenMP, Boost program_options, MKL, libaio, tcmalloc,
pthread, plus libnuma. For ASan/UBSan, use a separate Debug build with
`-DCMMH_READER_SANITIZERS=ON`, build `cmmh_reader_test`, then run
`ctest --test-dir <build> -R cmmh_reader_contract --output-on-failure`.

## Inputs and run

Use original Starling graph/partition/PQ files: `${PREFIX}_partition.bin`,
`${PREFIX}_pq_pivots.bin`, `${PREFIX}_pq_compressed.bin`, and the relayout graph
passed with `--disk_file_path`. An old CMM-H `_layout_map` is a different input
format. Optional memory navigation uses the original `--mem_L` and
`--mem_index_path`. Existing large indexes are not rewritten by this port.

```bash
./build/page_search/page_search \
  --storage_backend cmmh --cmmh_numa_node 1 \
  --cmmh_beam_workers -1 --cmmh_beam_first_cpu 1 \
  --data_type uint8 --dist_fn l2 \
  --index_path_prefix "$PREFIX" --disk_file_path "$GRAPH" \
  --query_file "$QUERIES" --result_path "$RESULT_PREFIX" \
  -T 1 -W 4 -K 10 -L 300 --use_ratio 0.3
```

Node1/helper CPUs1–3 are examples for W4: select the verified target topology
and pin the main search thread separately when measuring. The graph is
staged once into a `numa_alloc_onnode` backing before queries. The inherited
eight staging threads are not pipeline workers. The executable prints
NUMA/PFN verification hooks; allocation alone does not certify physical
residency. `--cmmh_wait_for_go` pauses before each measured L for controller
verification/cache reset and accepts `GO`. No VM/host settings are changed by
building or testing. `--cmmh_allocation_bytes 0` uses the graph file size.

CMM-H requires `--search_mode page`; SSD remains available through
`--storage_backend ssd` or the untouched reference executable. The wrapper
`scripts/run_page_search.sh` accepts `CMMH_NUMA_NODE`, `CMMH_BEAM_WORKERS`,
`CMMH_BEAM_FIRST_CPU`, and `CMMH_WAIT_FOR_GO`.

The recorded host validation passed 8,820 search comparisons, both CTest
cases, and the reader ASan/UBSan check. See [validation](docs/VALIDATION.md).
These are host functional and execution-order tests, not CMM-H device
performance measurements. The earlier barrier-based and buffered-port results
remain separate and must not be relabeled as results of this direct path.
