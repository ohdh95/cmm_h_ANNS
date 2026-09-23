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

layout_names=(identity starling-bnf native-margo)
orders=("0 1 2" "2 1 0")
printf '%s\n' CMMH_CELL_PLAN_V2 >"$plan"
for block in "${!orders[@]}"; do
    read -r -a order <<<"${orders[$block]}"
    position=0
    for layout_id in "${order[@]}"; do
        layout=${layout_names[$layout_id]}
        printf 'b%s-p%s-%s\t/pq/index\t/index/%s.index\t/map/%s.map\t/result/b%s-p%s-%s\t/query/block%s.bin\t/gt/block%s.bin\t/ids/block%s.u32bin\n' \
            "$block" "$position" "$layout" "$layout" "$layout" "$block" "$position" "$layout" "$block" "$block" "$block" >>"$plan"
        ((position += 1))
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
        --cmmh_helper_load false \
        --cmmh_helper_workers 0 \
        --cmmh_helper_queue_depth 0 \
        --cmmh_helper_lookahead 0 \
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
exp28_l=(50 100 150 200 250 300 350 400)
expect_rejection 'is one-shot and requires --cmmh_start_ordinal 0' \
    --cmmh_start_ordinal 1 \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'is one-shot and requires --cmmh_start_ordinal 0' \
    --cmmh_start_ordinal 3 \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --recall_at 10' \
    --cmmh_start_ordinal 0 \
    --recall_at 9 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"

if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$v1_plan" \
    --cmmh_start_ordinal 0 \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch false \
    --cmmh_helper_load false \
    --cmmh_helper_workers 0 \
    --cmmh_helper_queue_depth 0 \
    --cmmh_helper_lookahead 0 \
    --cmmh_wait_for_go \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --data_type uint8 --dist_fn l2 --num_nodes_to_cache 0 \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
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
    --recall_at 9 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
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
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 3 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --num_threads 8' \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 7 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --cmmh_numa_node 1' \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 2 \
    --search_io_limit "$unlimited_io"
expect_rejection 'requires --search_io_limit UINT32_MAX (4294967295)' \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit 4294967294
expect_rejection 'requires --use_reorder_data false (omit the flag)' \
    --recall_at 10 --search_list "${exp28_l[@]}" --beamwidth 4 --num_threads 8 --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" --use_reorder_data

if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$plan" \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch false \
    --cmmh_helper_load false \
    --cmmh_helper_workers 0 \
    --cmmh_helper_queue_depth 0 \
    --cmmh_helper_lookahead 0 \
    --cmmh_wait_for_go \
    --data_type uint8 \
    --dist_fn l2 \
    --num_nodes_to_cache 0 \
    --recall_at 10 \
    --search_list "${exp28_l[@]}" \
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

# EXP-30 must not obtain disabled helper settings from hidden defaults.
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
    --recall_at 10 \
    --search_list "${exp28_l[@]}" \
    --beamwidth 4 \
    --num_threads 8 \
    --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'formal CLI unexpectedly accepted implicit helper-load controls' >&2
    exit 1
fi
if ! grep -F -- 'requires explicit node-cache, zero-copy, CPU-prefetch, helper-load, helper-workers, helper-queue-depth, and helper-lookahead controls' "$output" >/dev/null; then
    printf '%s\n' 'formal CLI missing-helper-control rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

# EXP-30 keeps CPU hint and helper-load controls independent. Enabling both
# while omitting node-cache must still reach the full explicit-controls gate.
if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$plan" \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy true \
    --cmmh_cpu_prefetch true \
    --cmmh_helper_load true \
    --cmmh_helper_workers 2 \
    --cmmh_helper_queue_depth 32 \
    --cmmh_helper_lookahead 4 \
    --cmmh_wait_for_go \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --data_type uint8 \
    --dist_fn l2 \
    --recall_at 10 \
    --search_list "${exp28_l[@]}" \
    --beamwidth 4 \
    --num_threads 8 \
    --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'formal CLI unexpectedly accepted a missing explicit node-cache control' >&2
    exit 1
fi
if ! grep -F -- 'requires explicit node-cache, zero-copy, CPU-prefetch, helper-load, helper-workers, helper-queue-depth, and helper-lookahead controls' "$output" >/dev/null; then
    printf '%s\n' 'formal prefetch=true did not reach the explicit-controls gate' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

# Enabling CPU prefetch must not weaken the formal zero-copy requirement.
if "$search_binary" \
    --storage_backend cmmh \
    --cmmh_cell_plan "$plan" \
    --cmmh_allocation_bytes 92160004096 \
    --cmmh_zero_copy false \
    --cmmh_cpu_prefetch true \
    --cmmh_helper_load false \
    --cmmh_helper_workers 0 \
    --cmmh_helper_queue_depth 0 \
    --cmmh_helper_lookahead 0 \
    --cmmh_wait_for_go \
    --cmmh_timing_policy clock-monotonic-raw-primary-v1 \
    --data_type uint8 \
    --dist_fn l2 \
    --num_nodes_to_cache 0 \
    --recall_at 10 \
    --search_list "${exp28_l[@]}" \
    --beamwidth 4 \
    --num_threads 8 \
    --cmmh_numa_node 1 \
    --search_io_limit "$unlimited_io" >"$output" 2>&1; then
    printf '%s\n' 'formal CLI unexpectedly accepted zero-copy=false with prefetch=true' >&2
    exit 1
fi
if ! grep -F -- 'Formal BigANN360M CMM-H plan requires --cmmh_zero_copy true' "$output" >/dev/null; then
    printf '%s\n' 'formal prefetch=true zero-copy rejection contract mismatch' >&2
    sed -n '1,120p' "$output" >&2
    exit 1
fi

printf '%s\n' 'Formal EXP-30 helper-load CLI rejection tests: PASS'
