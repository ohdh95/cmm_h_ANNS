# Validation

The pipeline-control update was validated on 2026-11-27 from base commit
`e08e6ff950cfd0cad2c0da1507de016708b82340`. These are small host-RAM correctness
checks, not CMM-H/SSD device performance measurements. Fixture seed: 20261127.

## Current update

- Release build and CTest **3/3 PASS**; reader ASan/UBSan **PASS**.
- **49,644 exact comparisons** across the original SSD reference, production
  SSD/CMM-H, Page pipeline ON/OFF, and Beam backends. Building a Beam reference
  answer is excluded from this count. Separate relayout/CLI checks also pass.
- The original Page Search and original index/Beam Search implementations are
  compiled into an independent reference test executable. IDs, exact distance
  bits, logical page batches and legacy work counters are compared against it.
- Page ON/OFF and backend comparisons additionally check exact/PQ/centroid
  counters, seed/extra/cached expansions and logical node selection order.
- W1/2/4/8, H0/W−1, sigma 0/0.3/1, L10/25, I/O limits 1/4/100, cache OFF/ON,
  ties, duplicate neighbors, partial pages and repeated queries are covered.
- Fixtures include float32 (dimension32), int8/uint8 (dimension128), identity
  and permuted layouts, float31 with unaligned 252-byte records, and SQ.
- Beam results, node selection/expansion order and work agree before/after
  relayout. Multi-medoid fixtures verify mapping-aware centroid fallback.
  Identity layout and identity partition CLI results also agree.
- Both backends' forced-delay tests prove ON permits previous-page calculation
  while reads are pending, and OFF enters neither previous-page nor cached-node
  computation before completion. A separate test controller releases blocked
  reads in OFF mode; no computation-dependent release is used. Every submitted
  nonempty beam is collected exactly once, including cache-only rounds. The SSD
  test delays completion collection, not physical NAND service.
- Reader tests verify main+3 participation, one page per reader, serial/short/
  empty beams, partial cache-line coverage, record offsets, immutable backing,
  no direct-query page copy, bounds and errors from both caller and helpers.
- T2 CLI outputs agree with the untouched SSD reference for Page Search.
  The A–F mode/pipeline combinations, query CSV counters, JSON metadata, actual
  CPU time, helper attribution, trace ordering and node-cache construction are
  checked. An explicit disjoint CPU placement/GO-gate test runs when five
  contiguous allowed CPUs are available.
- Trace analysis tests union overlapping intervals before intersection, reject
  OFF preparation/computation overlap, and keep SSD completion/NAND service
  quantities unavailable when no device timestamps exist. All generated CLI
  traces are analyzed. The A–F runner's six dry-run commands were checked.

The internal persistent Page Search implementation reads the same runtime flag
and compiles with both wait positions. Its unavailable standalone range-search
entry point is not claimed as an independently exercised CLI path. Normal and
SQ Page Search are exercised at runtime.

`tests/reference_page_search.cpp` and `apps/ssd_reference.cpp` are untouched.
`tests/reference_pq_flash_index.cpp` preserves the pre-change index core so the
reference executable does not inherit the production medoid/layout fixes.
Both reference search/core hashes are checked by the test driver.

Run from the repository root:

```bash
cmake -S page_search -B build/page_search -DCMAKE_BUILD_TYPE=Release
cmake --build build/page_search -j4
ctest --test-dir build/page_search --output-on-failure

cmake -S page_search -B build/page_search-asan -DCMAKE_BUILD_TYPE=Debug -DCMMH_READER_SANITIZERS=ON
cmake --build build/page_search-asan --target cmmh_reader_test -j4
ctest --test-dir build/page_search-asan -R cmmh_reader_contract --output-on-failure
```

Fixtures, logs, results and `equivalence-results/summary.json` are generated in
the build directory. Test-only phase observations are not compiled into the
production executable. See [compact summary](validation-summary.json).

## Preserved earlier result

Before pipeline controls, `direct-main-beam-20261127-a1` at `e08e6ff` passed
8,820 comparisons, CTest 2/2, reader ASan/UBSan, and observed seven overlap rounds
for the main+3 partial-overlap implementation. That record is historical and
is not an OFF-mode result or a device performance measurement.

Actual Cylon/FEMU NAND counters, cache/NUMA/PFN validation, matched-recall A–F
performance and real-hardware MLP evaluation remain subsequent experiment
stages. No NAND counts or latency improvement are inferred from host tests.
