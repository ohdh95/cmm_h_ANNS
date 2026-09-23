#!/usr/bin/env bash
set -euo pipefail

if (( $# != 2 )); then
    printf 'usage: %s /path/to/build_disk_index /path/to/ssd/search_disk_index\n' "$0" >&2
    exit 2
fi

build_binary=$1
search_binary=$2
if [[ ! -x $build_binary ]]; then
    printf 'Disk-index build binary is not executable: %s\n' "$build_binary" >&2
    exit 2
fi
if [[ ! -x $search_binary ]]; then
    printf 'SSD search binary is not executable: %s\n' "$search_binary" >&2
    exit 2
fi

source_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
fixture=$source_root/rust/diskann/tests/data
result_dir=$(mktemp -d)
trap 'rm -rf -- "$result_dir"' EXIT
output=$result_dir/output.log
control=$result_dir/control.txt

"$build_binary" \
    --data_type float \
    --dist_fn l2 \
    --data_path "$fixture/siftsmall_learn_256pts.fbin" \
    --index_path_prefix "$result_dir/tiny" \
    --search_DRAM_budget 0.01 \
    --build_DRAM_budget 0.1 \
    --num_threads 1 \
    --max_degree 4 \
    --Lbuild 10 >"$result_dir/build.log" 2>&1

cpu_list=$(awk '/^Cpus_allowed_list:/ { print $2 }' /proc/self/status)
first_cpu=${cpu_list%%,*}
first_cpu=${first_cpu%%-*}

printf '%s\n' \
    'EXP33_GO_L B 20' \
    'EXP33_ACK_L B 20' >"$control"

taskset -c "$first_cpu" "$search_binary" \
    --storage_backend ssd \
    --data_type float \
    --dist_fn l2 \
    --index_path_prefix "$result_dir/tiny" \
    --disk_index_file "$result_dir/tiny_disk.index" \
    --query_file "$fixture/siftsmall_learn_256pts.fbin" \
    --gt_file null \
    --result_path "$result_dir/result" \
    --recall_at 10 \
    --search_list 20 \
    --beamwidth 2 \
    --num_threads 1 \
    --num_nodes_to_cache 0 \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --exp33_cell_name B \
    --exp33_wait_for_go <"$control" >"$output" 2>&1

grep -F -- 'compiled_backend=ssd' "$output" >/dev/null
grep -F -- 'DISKANN_IO_MODE blocking-odirect-pread per_thread_qd=1' "$output" >/dev/null
grep -F -- 'Caching 0 nodes around medoid(s)' "$output" >/dev/null
grep -F -- 'policy=clock-monotonic-raw-primary-v1 clock_id=CLOCK_MONOTONIC_RAW' "$output" >/dev/null
grep -F -- 'schema=cmmh-query-stats/v3 primary_clock=CLOCK_MONOTONIC_RAW' "$output" >/dev/null
grep -F -- 'EXP33_IO_GATE enabled=1 protocol=exp33-io-window-v1 scope=single-cell-per-l backend=ssd io_path=blocking-odirect-pread node_cache=0' "$output" >/dev/null
grep -F -- 'EXP33_L_READY cell=B backend=ssd l=20 expected_go="EXP33_GO_L B 20" wait_for_go=1' "$output" >/dev/null
grep -F -- 'EXP33_GO_L cell=B backend=ssd l=20 source=controller' "$output" >/dev/null
grep -F -- 'EXP33_L_MEASURED cell=B backend=ssd l=20 expected_ack="EXP33_ACK_L B 20" wait_for_ack=1' "$output" >/dev/null
grep -F -- 'EXP33_ACK_L cell=B backend=ssd l=20 source=controller' "$output" >/dev/null

ready_line=$(grep -nF -- 'EXP33_L_READY cell=B backend=ssd l=20 ' "$output" | cut -d: -f1)
go_line=$(grep -nF -- 'EXP33_GO_L cell=B backend=ssd l=20 ' "$output" | cut -d: -f1)
measured_line=$(grep -nF -- 'EXP33_L_MEASURED cell=B backend=ssd l=20 ' "$output" | cut -d: -f1)
ack_line=$(grep -nF -- 'EXP33_ACK_L cell=B backend=ssd l=20 ' "$output" | cut -d: -f1)
raw_stats_line=$(grep -nF -- 'RAW_QUERY_STATS cell=B l=20 ' "$output" | cut -d: -f1)
if ! (( ready_line < go_line && go_line < measured_line && measured_line < ack_line && ack_line < raw_stats_line )); then
    printf '%s\n' 'EXP-33 gate markers are not around only the query batch' >&2
    sed -n '1,160p' "$output" >&2
    exit 1
fi

raw_stats=$result_dir/result_20_query_stats.csv
[[ -s $raw_stats ]]
grep -F -- 'timing_policy,primary_clock,clock_error' "$raw_stats" >/dev/null
grep -F -- 'cmmh-query-stats/v3,B,20,0,' "$raw_stats" >/dev/null
grep -F -- 'clock-monotonic-raw-primary-v1,CLOCK_MONOTONIC_RAW,0,' "$raw_stats" >/dev/null

if grep -F -- 'CMM-H-only arguments were supplied to an SSD run' "$output" >/dev/null; then
    printf '%s\n' 'SSD raw timing was rejected as CMM-H-only' >&2
    exit 1
fi

if "$search_binary" \
    --storage_backend ssd \
    --data_type float --dist_fn l2 \
    --index_path_prefix /not-opened/prefix \
    --disk_index_file /not-opened/index \
    --query_file /not-opened/query \
    --gt_file null \
    --result_path /not-created/result \
    --recall_at 10 --search_list 20 --beamwidth 2 --num_threads 1 \
    --num_nodes_to_cache 1 --exp33_cell_name B --exp33_wait_for_go >"$output" 2>&1; then
    printf '%s\n' 'EXP-33 gate unexpectedly accepted a nonzero DiskANN node cache' >&2
    exit 1
fi
if ! grep -F -- '--exp33_wait_for_go requires --num_nodes_to_cache 0' "$output" >/dev/null; then
    printf '%s\n' 'EXP-33 node-cache rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

if "$search_binary" \
    --storage_backend ssd --data_type float --dist_fn l2 \
    --index_path_prefix /not-opened/prefix --disk_index_file /not-opened/index \
    --query_file /not-opened/query --gt_file null --result_path /not-created/result \
    --recall_at 10 --search_list 20 --beamwidth 2 --num_threads 1 \
    --num_nodes_to_cache 0 --exp33_wait_for_go >"$output" 2>&1; then
    printf '%s\n' 'EXP-33 gate unexpectedly accepted a missing cell name' >&2
    exit 1
fi
grep -F -- '--exp33_wait_for_go requires --exp33_cell_name exactly A, B, or C' "$output" >/dev/null

if "$search_binary" \
    --storage_backend ssd --data_type float --dist_fn l2 \
    --index_path_prefix /not-opened/prefix --disk_index_file /not-opened/index \
    --query_file /not-opened/query --gt_file null --result_path /not-created/result \
    --recall_at 10 --search_list 20 --beamwidth 2 --num_threads 1 \
    --num_nodes_to_cache 0 --exp33_cell_name identity --exp33_wait_for_go >"$output" 2>&1; then
    printf '%s\n' 'EXP-33 gate unexpectedly accepted a non-A/B/C cell name' >&2
    exit 1
fi
grep -F -- '--exp33_wait_for_go requires --exp33_cell_name exactly A, B, or C' "$output" >/dev/null

if "$search_binary" \
    --storage_backend ssd --data_type float --dist_fn l2 \
    --index_path_prefix /not-opened/prefix --disk_index_file /not-opened/index \
    --query_file /not-opened/query --gt_file null --result_path /not-created/result \
    --recall_at 10 --search_list 20 --beamwidth 2 --num_threads 1 \
    --num_nodes_to_cache 0 --exp33_cell_name B >"$output" 2>&1; then
    printf '%s\n' 'non-gated run unexpectedly accepted an EXP-33 cell name' >&2
    exit 1
fi
grep -F -- '--exp33_cell_name is valid only with --exp33_wait_for_go' "$output" >/dev/null

printf '%s\n' 'SSD CLOCK_MONOTONIC_RAW CLI test: PASS'
