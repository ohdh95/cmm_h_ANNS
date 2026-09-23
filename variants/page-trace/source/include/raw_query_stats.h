// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include "cmmh_timing_policy.h"
#include "percentile_stats.h"
#include "tsc_calibration.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace diskann
{

// Empty sidecar_path maps each row to itself. Otherwise the sidecar must be
// exactly expected_rows packed little-endian uint32 values with no header.
std::vector<uint32_t> load_original_query_ids(const std::string &sidecar_path, size_t expected_rows);
void require_original_query_id_permutation(const std::vector<uint32_t> &ids, size_t expected_rows);

std::string raw_query_stats_path(const std::string &result_prefix, uint32_t search_l);
std::string query_result_ids_path(const std::string &result_prefix, uint32_t search_l);
std::string query_result_dists_path(const std::string &result_prefix, uint32_t search_l);

// Run before READY so a pre-existing output aborts before the measured pass.
// Duplicate L values are also rejected because they map to the same file.
void require_raw_query_stats_outputs_absent(const std::string &result_prefix,
                                            const std::vector<uint32_t> &search_l_values, uint32_t recall_at);

// Preflight every file produced by a measured cell: raw per-query CSV plus the
// DiskANN ID and distance matrices. All paths must be absent before READY.
void require_measurement_outputs_absent(const std::string &result_prefix, const std::vector<uint32_t> &search_l_values,
                                        uint32_t recall_at);

// Write header + exactly row_count records to a temporary file, fsync it,
// verify the newline count, and publish it with a no-replace hard link.
void write_raw_query_stats_csv(const std::string &final_path, const std::string &cell_name, uint32_t search_l,
                               const QueryStats *stats, size_t row_count,
                               const std::vector<uint32_t> &original_query_ids, const TscCalibration &tsc_calibration,
                               CmmhTimingPolicy timing_policy);

// Publish the standard two-int32-header DiskANN result matrices without
// replacing any existing file. The encoded row/dimension header and file size
// are verified before publication.
void write_query_result_bins_no_replace(const std::string &result_prefix, uint32_t search_l, const uint32_t *ids,
                                        const float *distances, size_t row_count, size_t dimensions);

} // namespace diskann
