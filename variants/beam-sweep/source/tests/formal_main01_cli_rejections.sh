#!/usr/bin/env bash
set -euo pipefail

if (( $# != 1 )); then
    printf 'usage: %s /path/to/cmmh/search_disk_index\n' "$0" >&2
    exit 2
fi

search_binary=$1
if [[ ! -x $search_binary ]]; then
    printf 'CMM-H search binary is not executable: %s\n' "$search_binary" >&2
    exit 2
fi

fixture_dir=$(mktemp -d)
trap 'rm -rf -- "$fixture_dir"' EXIT
plan=$fixture_dir/formal-v2.tsv
v1_plan=$fixture_dir/parser-v1.tsv
output=$fixture_dir/output.log

layout_names=(identity starling)
orders=("0 1" "1 0" "0 1" "1 0" "0 1" "1 0")
printf '%s\n' CMMH_CELL_PLAN_V2 >"$plan"
for block in "${!orders[@]}"; do
    read -r -a order <<<"${orders[$block]}"
    for layout_id in "${order[@]}"; do
        layout=${layout_names[$layout_id]}
        printf 'block%s-%s\t/pq/index\t/index/%s.index\t/map/%s.map\t/result/block%s-%s\t/query/block%s.bin\t/gt/block%s.bin\t/ids/block%s.u32bin\n' \
            "$block" "$layout" "$layout" "$layout" "$block" "$layout" "$block" "$block" "$block" >>"$plan"
    done
done
printf '%s\n' CMMH_CELL_PLAN_V1 >"$v1_plan"
printf 'identity\t/pq/index\t/index/identity.index\t<identity>\t/result/identity\n' >>"$v1_plan"

expect_rejection()
{
    local expected=$1
    shift
    if "$search_binary" \
        --storage_backend cmmh \
        --cmmh_cell_plan "$plan" \
        --cmmh_allocation_bytes 92160004096 \
        --cmmh_zero_copy true \
        --cmmh_cpu_prefetch false \
        --cmmh_wait_for_go \
        --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
        --data_type uint8 \
        --dist_fn l2 \
        --num_nodes_to_cache 0 \
        "$@" >"$output" 2>&1; then
        printf 'formal CLI unexpectedly accepted invalid controls: %s\n' "$*" >&2
        exit 1
    fi
    if ! grep -F -- "$expected" "$output" >/dev/null; then
        printf 'formal CLI rejection did not contain: %s\n' "$expected" >&2
        sed -n '1,120p' "$output" >&2
        exit 1
    fi
}

unlimited_io=4294967295
exp23_l=(50 100 150 200 250 300 350 400)

if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$plan" \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch false \
    --cmmh_wait_for_go \
    --exp33_cell_name A \
    --exp33_wait_for_go \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --data_type uint8 --dist_fn l2 --num_nodes_to_cache 0 \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'formal CMM-H plan unexpectedly accepted the EXP-33 single-cell gate' >&2
    exit 1
fi
if ! grep -F -- '--exp33_wait_for_go requires single-cell mode; --cmmh_cell_plan is unsupported' "$output" >/dev/null; then
    printf '%s\n' 'EXP-33 multi-cell rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

if "$search_binary" \
    --storage_backend cmmh \
    --index_path_prefix /not-opened/prefix \
    --disk_index_file /not-opened/index \
    --result_path /not-created/result \
    --query_file /not-opened/query \
    --gt_file null \
    --cmmh_allocation_bytes 4096 \
    --cmmh_numa_node 1 \
    --cmmh_wait_for_go \
    --exp33_wait_for_go \
    --data_type uint8 --dist_fn l2 --num_nodes_to_cache 0 \
    --recall_at 10 --search_list 50 --beamwidth 4 --num_threads 1 >"$output" 2>&1; then
    printf '%s\n' 'single-cell run unexpectedly accepted both controller protocols' >&2
    exit 1
fi
if ! grep -F -- '--exp33_wait_for_go cannot be combined with --cmmh_wait_for_go' "$output" >/dev/null; then
    printf '%s\n' 'EXP-33 conflicting-protocol rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

expect_rejection 'must be an even two-layout block boundary' \
    --cmmh_start_ordinal 1 \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'must be less than 12' \
    --cmmh_start_ordinal 12 \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --recall_at 10' \
    --cmmh_start_ordinal 8 \
    --recall_at 9 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"

if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$v1_plan" \
    --cmmh_start_ordinal 0 \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch false \
    --cmmh_wait_for_go \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --data_type uint8 --dist_fn l2 --num_nodes_to_cache 0 \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'CMMH_CELL_PLAN_V1 unexpectedly accepted --cmmh_start_ordinal' >&2
    exit 1
fi
if ! grep -F -- '--cmmh_start_ordinal is valid only with a formal CMMH_CELL_PLAN_V2' "$output" >/dev/null; then
    printf '%s\n' 'non-formal start-ordinal rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

expect_rejection 'requires --recall_at 10' \
    --recall_at 9 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires exact ordered --search_list 50 100 150 200 250 300 350 400' \
    --recall_at 10 --search_list 50 100 150 200 250 300 350 --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires exact ordered --search_list 50 100 150 200 250 300 350 400' \
    --recall_at 10 --search_list 50 100 150 200 250 300 400 350 --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires exact ordered --search_list 50 100 150 200 250 300 350 400' \
    --recall_at 10 --search_list 50 100 150 200 250 300 350 400 450 --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --beamwidth 4' \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 3 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --num_threads 8' \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 7 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --cmmh_numa_node 1' \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 2 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --search_io_limit UINT32_MAX (4294967295)' \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit 4294967294
expect_rejection 'requires --use_reorder_data false (omit the flag)' \
    --recall_at 10 --search_list "${exp23_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" --use_reorder_data

if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$plan" \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch false \
    --cmmh_wait_for_go \
    --data_type uint8 \
    --dist_fn l2 \
    --num_nodes_to_cache 0 \
    --recall_at 10 \
    --search_list "${exp23_l[@]}" \
    --beamwidth 4 \
    --num_threads 8 \
    --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'formal CLI unexpectedly accepted an implicit timing policy' >&2
    exit 1
fi
if ! grep -F -- 'requires explicit --cmmh_timing_policy clock-monotonic-raw-primary-v1' "$output" >/dev/null; then
    printf '%s\n' 'formal CLI missing-policy rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

printf '%s\n' 'Formal EXP-23 CLI rejection tests: PASS'
