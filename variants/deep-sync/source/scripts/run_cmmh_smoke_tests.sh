#!/usr/bin/env bash
set -euo pipefail

source_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
test_build_dir=$(mktemp -d)
trap 'rm -rf -- "$test_build_dir"' EXIT

cxx=${CXX:-g++}
common_flags=(-std=c++17 -O2 -Wall -Wextra -Werror -I"$source_root/include")

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/fixed_record_layout_map_smoke.cpp" \
    "$source_root/src/fixed_record_layout_map.cpp" \
    -o "$test_build_dir/fixed_record_layout_map_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/cmmh_cell_protocol_smoke.cpp" \
    "$source_root/src/cmmh_cell_protocol.cpp" \
    -o "$test_build_dir/cmmh_cell_protocol_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/cmmh_index_backing_smoke.cpp" \
    "$source_root/src/cmmh_index_backing.cpp" \
    -fopenmp -lnuma -o "$test_build_dir/cmmh_index_backing_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/cmmh_helper_load_prefetcher_smoke.cpp" \
    "$source_root/src/cmmh_helper_load_prefetcher.cpp" \
    -pthread -o "$test_build_dir/cmmh_helper_load_prefetcher_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/raw_query_stats_smoke.cpp" \
    "$source_root/src/raw_query_stats.cpp" \
    "$source_root/src/tsc_calibration.cpp" \
    -o "$test_build_dir/raw_query_stats_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/tsc_calibration_smoke.cpp" \
    "$source_root/src/tsc_calibration.cpp" \
    -o "$test_build_dir/tsc_calibration_smoke"

"$cxx" "${common_flags[@]}" \
    "$source_root/tests/monotonic_raw_timing_smoke.cpp" \
    -o "$test_build_dir/monotonic_raw_timing_smoke"

"$test_build_dir/fixed_record_layout_map_smoke"
"$test_build_dir/cmmh_cell_protocol_smoke"
"$test_build_dir/cmmh_index_backing_smoke"
"$test_build_dir/cmmh_helper_load_prefetcher_smoke"
"$test_build_dir/raw_query_stats_smoke"
"$test_build_dir/tsc_calibration_smoke"
"$test_build_dir/monotonic_raw_timing_smoke"
"$source_root/tests/cmmh_stage_ownership_order.sh"

if [[ -n ${CMMH_SEARCH_BINARY:-} ]]; then
    "$source_root/tests/formal_main01_cli_rejections.sh" "$CMMH_SEARCH_BINARY"
fi

printf '%s\n' "CMM-H focused smoke tests: PASS"
