# CMM-H helper-load prefetch experiment

This path is a control experiment for the case where a cold-page x86
`PREFETCHT0` is discarded before KVM sees an EPT violation. It is not an x86
prefetch instruction and must not be reported as one. A helper worker performs
a normal volatile one-byte load from the first byte of a selected 4 KiB CMM-H
page. That load can trap on a cold page and start Cylon's demand NAND path while
the search thread continues computing.

The path is independent of `--cmmh_cpu_prefetch`. Formal runs must explicitly
provide all four controls:

- `--cmmh_helper_load true|false`
- `--cmmh_helper_workers N`
- `--cmmh_helper_queue_depth N`
- `--cmmh_helper_lookahead N`

Disabled mode is exactly `false/0/0/0`. Enabled mode requires positive values,
`lookahead <= queue_depth`, and `lookahead <= beamwidth`. At each beam
iteration, DiskANN non-blockingly submits at most `lookahead` upcoming frontier
pages to one process-wide bounded queue. Pages already queued or being loaded
are deduplicated. Queue-full submissions are recorded and fall back naturally
to the later search-thread demand load. Deduplication ends when a worker load
finishes, so an evicted page may be submitted again.

Each L measurement begins with an idle queue and reset helper metrics. Its end
timestamp is taken only after the queue and workers are idle. The tail drain is
therefore included in batch QPS/latency and helper work cannot leak across the
controller's per-L cache/counter barrier. `CMMH_HELPER_LOAD_METRICS` records all
submissions, queue decisions, processed loads, bytes touched, and peak queue and
worker occupancy. Metric conservation is checked before results are published.

## CPU placement requirement

The code intentionally does not choose CPUs: helper threads inherit the process
CPU mask and are named `cmmh-hlp-N`. The READY-time
`CMMH_HELPER_AFFINITY_HOOK` exposes their `/proc/<pid>/task/*/comm` files so the
controller can pin and verify them. Automatic pinning would hide a
machine-specific policy inside the binary and could silently change the search
thread placement.

Do not run eight search threads plus enabled helpers on only eight vCPUs; that
mixes CPU oversubscription with the I/O-overlap effect. The frozen formal plan
currently requires eight search threads, so its clean configuration needs at
least 16 guest vCPUs, the same search-thread CPUs in OFF and ON cells, and a
disjoint helper CPU set in ON cells. An alternative 8-vCPU experiment must first
revise and record the formal plan to use four search threads and at most four
helper workers in both paired controls.
