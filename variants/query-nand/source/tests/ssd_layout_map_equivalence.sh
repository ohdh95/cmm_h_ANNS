#!/usr/bin/env bash
set -euo pipefail

if (( $# != 3 )); then
    printf 'usage: %s BUILD_INDEX SEARCH_INDEX FLOAT_TO_INT8\n' "$0" >&2
    exit 2
fi

build_binary=$1
search_binary=$2
convert_binary=$3
for binary in "$build_binary" "$search_binary" "$convert_binary"; do
    if [[ ! -x $binary ]]; then
        printf 'required binary is not executable: %s\n' "$binary" >&2
        exit 2
    fi
done

source_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
fixture=$source_root/rust/diskann/tests/data
test_dir=$(mktemp -d)
trap 'rm -rf -- "$test_dir"' EXIT

cxx=${CXX:-g++}
"$cxx" -std=c++17 -O2 -Wall -Wextra -Werror \
    "$source_root/tests/make_fixed_record_relayout.cpp" -o "$test_dir/make_relayout"

"$convert_binary" "$fixture/siftsmall_learn_256pts.fbin" "$test_dir/base.i8bin" 128 254 \
    >"$test_dir/convert.log" 2>&1
"$build_binary" \
    --data_type int8 \
    --dist_fn l2 \
    --data_path "$test_dir/base.i8bin" \
    --index_path_prefix "$test_dir/tiny" \
    --search_DRAM_budget 0.01 \
    --build_DRAM_budget 0.1 \
    --num_threads 1 \
    --max_degree 31 \
    --Lbuild 50 >"$test_dir/build.log" 2>&1

"$test_dir/make_relayout" \
    "$test_dir/tiny_disk.index" \
    "$test_dir/tiny_relaid.index" \
    "$test_dir/reverse.partition" >"$test_dir/relayout.log" 2>&1

if cmp -s "$test_dir/tiny_disk.index" "$test_dir/tiny_relaid.index"; then
    printf '%s\n' 'relayout fixture did not move records' >&2
    exit 1
fi

cpu_list=$(awk '/^Cpus_allowed_list:/ { print $2 }' /proc/self/status)
first_cpu=${cpu_list%%,*}
first_cpu=${first_cpu%%-*}

common_args=(
    --storage_backend ssd
    --data_type int8
    --dist_fn l2
    --index_path_prefix "$test_dir/tiny"
    --query_file "$test_dir/base.i8bin"
    --gt_file null
    --recall_at 10
    --search_list 50
    --beamwidth 2
    --num_threads 1
    --num_nodes_to_cache 0
    --cmmh_timing_policy clock-monotonic-raw-primary-v1
)

taskset -c "$first_cpu" "$search_binary" "${common_args[@]}" \
    --disk_index_file "$test_dir/tiny_disk.index" \
    --result_path "$test_dir/identity" >"$test_dir/identity.log" 2>&1
taskset -c "$first_cpu" "$search_binary" "${common_args[@]}" \
    --disk_index_file "$test_dir/tiny_relaid.index" \
    --layout_map_file "$test_dir/reverse.partition" \
    --result_path "$test_dir/relaid" >"$test_dir/relaid.log" 2>&1

grep -F -- 'compiled_backend=ssd' "$test_dir/identity.log" >/dev/null
grep -F -- 'Caching 0 nodes around medoid(s)' "$test_dir/identity.log" >/dev/null
grep -F -- 'SSD layout map validated:' "$test_dir/relaid.log" >/dev/null
grep -F -- 'policy=clock-monotonic-raw-primary-v1 clock_id=CLOCK_MONOTONIC_RAW' "$test_dir/relaid.log" >/dev/null
grep -F -- 'clock-monotonic-raw-primary-v1,CLOCK_MONOTONIC_RAW,0,' \
    "$test_dir/relaid_50_query_stats.csv" >/dev/null
cmp "$test_dir/identity_50_idx_uint32.bin" "$test_dir/relaid_50_idx_uint32.bin"
cmp "$test_dir/identity_50_dists_float.bin" "$test_dir/relaid_50_dists_float.bin"

printf '%s\n' 'SSD fixed-record layout-map equivalence test: PASS'
