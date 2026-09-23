#!/usr/bin/env bash
set -euo pipefail

source_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
app=$source_root/apps/search_disk_index.cpp
pq=$source_root/src/pq_flash_index.cpp

stage_line=$(grep -nF 'cmmh_backing->stage_file(cell.disk_index_file);' "$app" | cut -d: -f1)
barrier_line=$(grep -nF 'cmmh_staged_ack_gate(cell.name, std::cin, diskann::cout);' "$app" | cut -d: -f1)
search_line=$(grep -nF 'cell_result = run_cell(' "$app" | head -n1 | cut -d: -f1)
formal_plan_line=$(grep -nF 'diskann::validate_formal_cmmh_cell_plan(cells);' "$app" | cut -d: -f1)
start_range_line=$(grep -nF 'active_cells = diskann::validate_formal_cmmh_start_ordinal(cmmh_start_ordinal, cells.size());' "$app" | cut -d: -f1)
cell_ready_line=$(grep -nF 'diskann::cmmh_ready_go_gate(cell_name, wait_for_go, std::cin, diskann::cout);' "$app" | cut -d: -f1)
per_l_ready_line=$(grep -nF 'diskann::cmmh_l_ready_go_gate(cell_name, L, wait_for_go, std::cin, diskann::cout);' "$app" | cut -d: -f1)
measurement_begin_line=$(grep -nF 'perf_on();' "$app" | head -n1 | cut -d: -f1)
raw_publish_line=$(grep -nF 'diskann::write_raw_query_stats_csv(raw_stats_file' "$app" | cut -d: -f1)
result_publish_line=$(grep -nF 'diskann::write_query_result_bins_no_replace(result_output_prefix, L' "$app" | cut -d: -f1)
per_l_measured_line=$(grep -nF 'diskann::cmmh_l_measured_ack_gate(cell_name, L, wait_for_go, std::cin, diskann::cout);' "$app" | cut -d: -f1)
cell_measured_line=$(grep -nF 'diskann::cmmh_measured_ack_gate(cell.name, cmmh_wait_for_go, std::cin, diskann::cout);' "$app" | cut -d: -f1)

if [[ -z $stage_line || -z $barrier_line || -z $search_line ]] ||
   (( stage_line >= barrier_line || barrier_line >= search_line )); then
    printf '%s\n' 'CMM-H app stage/barrier/search source order is invalid' >&2
    exit 1
fi
if grep -F -- '->stage_file(' "$pq" >/dev/null; then
    printf '%s\n' 'PQFlashIndex still owns CMM-H staging' >&2
    exit 1
fi
if ! grep -F -- '->require_staged_file(_disk_index_file);' "$pq" >/dev/null; then
    printf '%s\n' 'PQFlashIndex app-stage validation is missing' >&2
    exit 1
fi
if [[ -z $formal_plan_line || -z $start_range_line ]] || (( formal_plan_line >= start_range_line )); then
    printf '%s\n' 'CMM-H suffix selection can bypass full formal-plan validation' >&2
    exit 1
fi
if [[ -z $cell_ready_line || -z $per_l_ready_line || -z $measurement_begin_line || -z $raw_publish_line ||
      -z $result_publish_line || -z $per_l_measured_line || -z $cell_measured_line ]] ||
   (( cell_ready_line >= per_l_ready_line || per_l_ready_line >= measurement_begin_line ||
      measurement_begin_line >= raw_publish_line || raw_publish_line >= result_publish_line ||
      result_publish_line >= per_l_measured_line || search_line >= cell_measured_line )); then
    printf '%s\n' 'CMM-H cell/per-L gate and publication source order is invalid' >&2
    exit 1
fi
if ! grep -F -- '<< " search_lists=" << search_lists' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H full-vector L provenance marker is missing' >&2
    exit 1
fi
if ! grep -F -- 'for (size_t active_ordinal = 0; active_ordinal < active_cells.cell_count; ++active_ordinal)' "$app" >/dev/null ||
   ! grep -F -- 'const size_t logical_ordinal = active_cells.start_ordinal + active_ordinal;' "$app" >/dev/null ||
   ! grep -F -- 'const auto &cell = cells[logical_ordinal];' "$app" >/dev/null ||
   ! grep -F -- 'cmmh_helper_pair_smoke || cmmh_helper_paired_formal || cmmh_helper_block0_formal;' "$app" >/dev/null ||
   ! grep -F -- 'retained_helper_pair ? active_ordinal / 2 + 1 : active_ordinal + 1;' "$app" >/dev/null ||
   ! grep -F -- 'cmmh_backing->generation() != expected_generation' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H suffix logical-ordinal/backing-generation contract is missing' >&2
    exit 1
fi
if ! grep -F -- 'cells = diskann::make_cmmh_helper_paired_formal_cells(cells);' "$app" >/dev/null ||
   ! grep -F -- 'cells = diskann::make_cmmh_helper_block0_formal_cells(cells);' "$app" >/dev/null ||
   ! grep -F -- 'const bool helper_pair_first_cell = retained_helper_pair && active_ordinal % 2 == 0;' "$app" >/dev/null ||
   ! grep -F -- 'retained_helper_pair && diskann::cmmh_helper_pair_enabled_for_cell(cell);' "$app" >/dev/null ||
   ! grep -F -- 'retained_helper_pair && !helper_pair_enabled ? diskann::CmmhHelperLoadConfig{} : cmmh_helper_config;' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H formal retained helper-pair contract is missing' >&2
    exit 1
fi
if ! grep -F -- 'full_cell_count=' "$app" >/dev/null ||
   ! grep -F -- 'active_start_ordinal=' "$app" >/dev/null ||
   ! grep -F -- 'active_cell_count=' "$app" >/dev/null ||
   ! grep -F -- 'base_cell_count=' "$app" >/dev/null ||
   ! grep -F -- 'measurement_cell_count=' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H suffix startup provenance is incomplete' >&2
    exit 1
fi
if ! grep -F -- 'diskann::make_cmmh_cell_count_provenance(base_cell_count, cells.size(), retained_helper_pair);' "$app" >/dev/null ||
   ! grep -F -- 'active_cells.cell_count != cell_count_provenance.measurement_cell_count' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H base/measurement cell-count binding is missing' >&2
    exit 1
fi
if ! grep -F -- '<< " cells=" << active_cells.cell_count' "$app" >/dev/null ||
   ! grep -F -- '<< " full_cell_count=" << cells.size()' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H suffix startup active/full cell-count semantics are invalid' >&2
    exit 1
fi
if ! grep -F -- 'schema=cmmh-query-stats/v3 primary_clock=CLOCK_MONOTONIC_RAW' "$app" >/dev/null ||
   ! grep -F -- 'diskann::cout << " tsc_hz="' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H v3/v2 RAW_QUERY_STATS marker split is missing' >&2
    exit 1
fi
if ! grep -F -- 'raw_primary ? "rdtscp-clock-monotonic-raw" : "rdtscp-clock_monotonic-raw"' "$app" >/dev/null; then
    printf '%s\n' 'CMM-H v3/v2 TSC method-token split is missing' >&2
    exit 1
fi

printf '%s\n' 'CMM-H stage ownership/order test: PASS'
