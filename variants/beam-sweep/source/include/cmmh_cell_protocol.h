// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace diskann
{

struct CmmhCell
{
    std::string name;
    std::string index_path_prefix;
    std::string disk_index_file;
    std::string layout_map_file; // empty means identity placement
    std::string result_path;
    std::string query_file;     // empty only for V1 parser compatibility
    std::string gt_file;        // empty only for V1 parser compatibility
    std::string query_ids_file; // packed little-endian u32; empty means row index
};

// Format:
//   CMMH_CELL_PLAN_V1
//   name<TAB>index_prefix<TAB>disk.index<TAB>layout.map-or-<identity><TAB>result_prefix
//
//   CMMH_CELL_PLAN_V2
//   name<TAB>index_prefix<TAB>disk.index<TAB>layout.map-or-<identity><TAB>result_prefix
//       <TAB>query.bin<TAB>ground-truth.bin-or-<none><TAB>source-row-ids.u32bin-or-<row-index>
std::vector<CmmhCell> load_cmmh_cell_plan(const std::string &path);

// Strict EXP-22 formal protocol: six consecutive two-layout blocks, each of
// the AB and BA execution orders exactly three times, one input permutation
// per block, and explicit maps (including identity) for every cell.
void validate_formal_cmmh_cell_plan(const std::vector<CmmhCell> &cells);

struct CmmhActiveCellRange
{
    size_t start_ordinal;
    size_t cell_count;
};

// Select a suffix of an already validated 12-cell formal plan. Continuations
// may start only at a two-layout block boundary and must leave at least one
// complete block to execute.
CmmhActiveCellRange validate_formal_cmmh_start_ordinal(uint32_t start_ordinal, size_t full_cell_count);

// Fail closed unless the fixed EXP-23 L-sweep/runtime controls are selected.
// This validator is called only for a formal CMMH_CELL_PLAN_V2; SSD and
// single-cell behavior remains configurable as before.
void validate_formal_cmmh_exp23_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data);

// Encode every ordered L value in one whitespace-free provenance token.
// Empty lists are rejected so CMMH_RUN_CONFIG cannot publish an ambiguous
// search_lists= field.
std::string format_cmmh_search_list_csv(const std::vector<uint32_t> &search_list);

// Emit READY only after staging and hook emission. With wait_for_go enabled,
// accept exactly "GO <cell-name>" from the control stream.
void cmmh_ready_go_gate(const std::string &cell_name, bool wait_for_go, std::istream &control, std::ostream &output);

// Per-L EXP-23 measurement gate. The accepted controller command is exactly
// "GO_L <cell-name> <L>"; neither a different cell nor a different L may
// release the pass.
void cmmh_l_ready_go_gate(const std::string &cell_name, uint32_t search_l, bool wait_for_go, std::istream &control,
                          std::ostream &output);

// First-formal-stage-only gate. The marker and accepted command are exact so
// the controller can attest the newly populated backing/FTL state before any
// PQ, layout-map, medoid, or graph access is allowed.
void cmmh_staged_ack_gate(const std::string &cell_name, std::istream &control, std::ostream &output);

// Emit MEASURED after result publication and index-object destruction. With
// wait_for_ack enabled, do not permit the next stage (including after the last
// cell) until the controller supplies exactly "ACK <cell-name>".
void cmmh_measured_ack_gate(const std::string &cell_name, bool wait_for_ack, std::istream &control,
                            std::ostream &output);

// Per-L EXP-23 publication gate. Emit the marker only after raw query stats
// and result ID/distance bins are durable. Accept exactly
// "ACK_L <cell-name> <L>" before advancing to the next L.
void cmmh_l_measured_ack_gate(const std::string &cell_name, uint32_t search_l, bool wait_for_ack, std::istream &control,
                              std::ostream &output);

// EXP-33 diagnostic-kernel measurement gate for a single-cell CMM-H or
// blocking-O_DIRECT SSD run.  These gates deliberately use a protocol that
// cannot be confused with the formal CMM-H EXP-23 controller.  READY is
// emitted after all index/PQ/query startup work and accepts exactly
// "EXP33_GO_L <cell-name> <L>".
void exp33_l_ready_go_gate(const std::string &cell_name, const std::string &backend, uint32_t search_l,
                           std::istream &control, std::ostream &output, uint32_t beamwidth = 0);

// Emit MEASURED immediately after the query batch has joined, then accept
// exactly "EXP33_ACK_L <cell-name> <L>".  The controller disables and
// snapshots kernel instrumentation before sending the ACK, so result-file
// publication is outside the kernel measurement window.
void exp33_l_measured_ack_gate(const std::string &cell_name, const std::string &backend, uint32_t search_l,
                               std::istream &control, std::ostream &output, uint32_t beamwidth = 0);

} // namespace diskann
