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

// Expand one ordinary single-cell request into the retained-stage EXP-30
// helper OFF/ON pair. Both cells deliberately reference the same index and
// query inputs; only their names and no-overwrite result prefixes differ.
std::vector<CmmhCell> make_cmmh_helper_pair_cells(const CmmhCell &source);

// Expand an already validated six-cell EXP-28 formal plan into adjacent
// helper OFF/ON pairs.  Each pair retains identical index/layout/query inputs
// and differs only in its unique cell name and no-overwrite result prefix.
std::vector<CmmhCell> make_cmmh_helper_paired_formal_cells(const std::vector<CmmhCell> &sources);

// Expand an already validated EXP-31 Block-0 plan into three adjacent
// helper OFF/ON pairs. Unlike EXP-30, this mode deliberately has no reverse
// block and therefore always runs OFF before ON for every layout.
std::vector<CmmhCell> make_cmmh_helper_block0_formal_cells(const std::vector<CmmhCell> &sources);

// Return the configured condition encoded by an expanded pair-cell suffix.
// Reject ordinary or malformed cells instead of silently selecting a mode.
bool cmmh_helper_pair_enabled_for_cell(const CmmhCell &cell);

struct CmmhCellCountProvenance
{
    size_t base_cell_count;
    size_t measurement_cell_count;
};

// Bind startup provenance to the unexpanded input-plan count and the actual
// measurement-cell count. Retained pairing must expand every base cell once.
CmmhCellCountProvenance make_cmmh_cell_count_provenance(size_t base_cell_count,
                                                        size_t measurement_cell_count,
                                                        bool retained_helper_pair);

// Strict EXP-28 formal protocol: two consecutive three-layout blocks. The
// orders are identity/starling-bnf/native-margo and its reverse, with one
// input permutation per block and explicit maps for every cell.
void validate_formal_cmmh_cell_plan(const std::vector<CmmhCell> &cells);

// Strict EXP-31 Block-0 protocol: exactly identity, starling-bnf, and
// native-margo in that order, sharing one explicit query permutation and
// using an explicit layout map for every cell (including identity).
void validate_formal_cmmh_block0_cell_plan(const std::vector<CmmhCell> &cells);

struct CmmhActiveCellRange
{
    size_t start_ordinal;
    size_t cell_count;
};

// Require the one-shot start (ordinal zero) for an already validated 6-cell
// formal plan. EXP-28 does not admit a partial-plan continuation.
CmmhActiveCellRange validate_formal_cmmh_start_ordinal(uint32_t start_ordinal, size_t full_cell_count);

// EXP-31 is also a one-shot protocol, but its unexpanded input contains three
// Block-0 base cells rather than the six cells required by EXP-28/30.
CmmhActiveCellRange validate_formal_cmmh_block0_start_ordinal(uint32_t start_ordinal, size_t full_cell_count);

// Fail closed unless the fixed EXP-28 L-sweep/runtime controls are selected.
// This validator is called only for a formal CMMH_CELL_PLAN_V2; SSD and
// single-cell behavior remains configurable as before.
void validate_formal_cmmh_exp28_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data);

// EXP-31 isolates intra-query helper overlap: one search thread, a four-wide
// beam, and four blocking helper workers. The ordered L sweep is configurable
// but must be non-empty, strictly increasing, and contain only L >= recall_at.
void validate_formal_cmmh_exp31_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data, bool cpu_prefetch,
                                        bool helper_load, uint32_t helper_workers, uint32_t helper_queue_depth,
                                        uint32_t helper_lookahead);

// Encode every ordered L value in one whitespace-free provenance token.
// Empty lists are rejected so CMMH_RUN_CONFIG cannot publish an ambiguous
// search_lists= field.
std::string format_cmmh_search_list_csv(const std::vector<uint32_t> &search_list);

// Emit READY only after staging and hook emission. With wait_for_go enabled,
// accept exactly "GO <cell-name>" from the control stream.
void cmmh_ready_go_gate(const std::string &cell_name, bool wait_for_go, std::istream &control, std::ostream &output);

// Per-L EXP-28 measurement gate. The accepted controller command is exactly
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

// Per-L EXP-28 publication gate. Emit the marker only after raw query stats
// and result ID/distance bins are durable. Accept exactly
// "ACK_L <cell-name> <L>" before advancing to the next L.
void cmmh_l_measured_ack_gate(const std::string &cell_name, uint32_t search_l, bool wait_for_ack, std::istream &control,
                              std::ostream &output);

} // namespace diskann
