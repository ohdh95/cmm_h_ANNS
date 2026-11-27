# Validation

Recorded on 2026-11-27; run `direct-main-beam-20261127-a1`.
These are host-RAM correctness checks, not measurements of CMM-H hardware latency.
The graph fixtures are small and deterministic (random seed 20261127).

- Release build and both CTest cases passed.
- 8,820 comparisons matched IDs, distances, logical page batches, and work counters.
- W1 uses the caller, W2 uses caller+1 helper, W4 uses caller+3 helpers.
- Each reader owns one page per parallel beam; singleton/short/empty beams and
  serial H0 mode were checked. Both caller and helper load errors are recoverable.
- The actual search-loop probe observed seven rounds of previous-page computation
  while current helper loads were held pending. Only the search thread computes.
- Direct queries copied zero graph-page bytes and did not mutate backing memory.
- T2 CLI output matched the untouched SSD reference for automatic H3, explicit H3,
  and serial H0. Invalid W4/H1 and W4/H4 settings were rejected.
- Reader ASan/UBSan validation passed.

Search fixtures cover float32 (dimension32), int8/uint8 (dimension128), identity
and permuted page layouts, cache OFF/ON, sigma 0/0.3/1, W1/2/4, L10/25,
I/O limits 1/4/100, ties, duplicate neighbors and partial pages. An additional
float31 fixture covers unaligned 252-byte records and zero padding.
The original source hash is pinned in `source-provenance.json` and checked by
the test driver. The SSD reference executable compiles that original loop.

Run from the repository root:

```bash
cmake -S page_search -B build/page_search -DCMAKE_BUILD_TYPE=Release
cmake --build build/page_search -j4
ctest --test-dir build/page_search --output-on-failure

cmake -S page_search -B build/page_search-asan -DCMAKE_BUILD_TYPE=Debug -DCMMH_READER_SANITIZERS=ON
cmake --build build/page_search-asan --target cmmh_reader_test -j4
ctest --test-dir build/page_search-asan -R cmmh_reader_contract --output-on-failure
```

The tests regenerate fixtures, output logs and `equivalence-results/summary.json`
under the selected build directory. Test observation hooks are not compiled into
the production executable. [Compact recorded summary](validation-summary.json).
