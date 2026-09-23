// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_cell_protocol.h"

#include <cstdio>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unistd.h>

namespace
{
void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}
} // namespace

int main()
{
    {
        const auto formal_paired = diskann::make_cmmh_cell_count_provenance(6, 12, true);
        require(formal_paired.base_cell_count == 6 && formal_paired.measurement_cell_count == 12,
                "formal paired cell-count provenance differs");
        const auto formal_plain = diskann::make_cmmh_cell_count_provenance(6, 6, false);
        require(formal_plain.base_cell_count == 6 && formal_plain.measurement_cell_count == 6,
                "formal plain cell-count provenance differs");
        const auto smoke_paired = diskann::make_cmmh_cell_count_provenance(1, 2, true);
        require(smoke_paired.base_cell_count == 1 && smoke_paired.measurement_cell_count == 2,
                "smoke paired cell-count provenance differs");
        const auto block0_paired = diskann::make_cmmh_cell_count_provenance(3, 6, true);
        require(block0_paired.base_cell_count == 3 && block0_paired.measurement_cell_count == 6,
                "EXP-31 Block-0 paired cell-count provenance differs");
        const auto single_plain = diskann::make_cmmh_cell_count_provenance(1, 1, false);
        require(single_plain.base_cell_count == 1 && single_plain.measurement_cell_count == 1,
                "single plain cell-count provenance differs");
        for (const auto &invalid : {std::make_tuple(0UL, 0UL, false), std::make_tuple(6UL, 6UL, true),
                                    std::make_tuple(6UL, 12UL, false)})
        {
            bool rejected = false;
            try
            {
                (void)diskann::make_cmmh_cell_count_provenance(std::get<0>(invalid), std::get<1>(invalid),
                                                               std::get<2>(invalid));
            }
            catch (const std::invalid_argument &)
            {
                rejected = true;
            }
            require(rejected, "invalid base/measurement cell-count provenance was accepted");
        }
    }
    {
        const diskann::CmmhCell source{"identity", "/index/prefix", "/index/disk.index", "", "/result/base",
                                          "/query/one.fbin", "/query/gt.bin", ""};
        const auto pair = diskann::make_cmmh_helper_pair_cells(source);
        require(pair.size() == 2, "EXP-30 helper pair size differs");
        require(pair[0].name == "helper-off" && pair[1].name == "helper-on", "helper pair names differ");
        require(pair[0].result_path == "/result/base_off" && pair[1].result_path == "/result/base_on",
                "helper pair result prefixes differ");
        require(pair[0].disk_index_file == pair[1].disk_index_file && pair[0].query_file == pair[1].query_file,
                "helper pair does not retain identical index/query paths");
    }
    char pattern[] = "/tmp/diskann-cell-plan-XXXXXX";
    const int fd = ::mkstemp(pattern);
    if (fd < 0)
        throw std::runtime_error("mkstemp failed");
    ::close(fd);
    {
        std::ofstream out(pattern, std::ios::trunc);
        out << "CMMH_CELL_PLAN_V1\n"
            << "identity\t/prefix\t/identity.index\t<identity>\t/result/identity\n"
            << "starling\t/prefix\t/starling.index\t/starling.map\t/result/starling\n";
    }

    try
    {
        const auto cells = diskann::load_cmmh_cell_plan(pattern);
        require(cells.size() == 2, "cell count mismatch");
        require(cells[0].layout_map_file.empty(), "identity unexpectedly has a map");
        require(cells[1].layout_map_file == "/starling.map", "Starling map mismatch");
        require(cells[0].query_file.empty(), "V1 unexpectedly has a per-cell query");

        {
            std::ofstream out(pattern, std::ios::trunc);
            out << "CMMH_CELL_PLAN_V2\n";
            const size_t orders[2][3] = {{0, 1, 2}, {2, 1, 0}};
            const char *layout_names[3] = {"identity", "starling-bnf", "native-margo"};
            for (size_t block = 0; block < 2; ++block)
            {
                for (size_t position = 0; position < 3; ++position)
                {
                    const size_t layout = orders[block][position];
                    const size_t cell = block * 3 + position;
                    out << "b" << block << "-p" << position << "-" << layout_names[layout] << "\t/prefix\t/index/"
                        << layout_names[layout] << ".index\t/layout/" << layout_names[layout]
                        << ".map\t/result/cell" << cell << "\t/query/block" << block << ".bin\t/gt/block" << block
                        << ".bin\t/query/block" << block << ".ids.u32bin\n";
                }
            }
        }
        const auto v2_cells = diskann::load_cmmh_cell_plan(pattern);
        require(v2_cells.size() == 6, "V2 did not preserve all 6 cells");
        diskann::validate_formal_cmmh_cell_plan(v2_cells);
        require(v2_cells[0].query_file == "/query/block0.bin", "V2 query mismatch");
        require(v2_cells[5].gt_file == "/gt/block1.bin", "V2 ground truth mismatch");
        require(v2_cells[5].query_ids_file == "/query/block1.ids.u32bin", "V2 query-ID mismatch");

        const auto paired_formal = diskann::make_cmmh_helper_paired_formal_cells(v2_cells);
        require(paired_formal.size() == 12, "formal helper pairing did not produce 12 cells");
        const std::vector<std::string> expected_paired_names{
            "b0-p0-identity-helper-off",       "b0-p0-identity-helper-on",
            "b0-p1-starling-bnf-helper-off",   "b0-p1-starling-bnf-helper-on",
            "b0-p2-native-margo-helper-off",   "b0-p2-native-margo-helper-on",
            "b1-p0-native-margo-helper-on",    "b1-p0-native-margo-helper-off",
            "b1-p1-starling-bnf-helper-on",    "b1-p1-starling-bnf-helper-off",
            "b1-p2-identity-helper-on",        "b1-p2-identity-helper-off",
        };
        std::set<std::string> paired_results;
        for (size_t source_index = 0; source_index < v2_cells.size(); ++source_index)
        {
            const auto &source = v2_cells[source_index];
            const auto &first = paired_formal[source_index * 2];
            const auto &second = paired_formal[source_index * 2 + 1];
            require(first.name == expected_paired_names[source_index * 2] &&
                        second.name == expected_paired_names[source_index * 2 + 1],
                    "formal helper-pair counterbalanced name order differs");
            require(diskann::cmmh_helper_pair_enabled_for_cell(first) == (source_index >= 3) &&
                        diskann::cmmh_helper_pair_enabled_for_cell(second) == (source_index < 3),
                    "formal helper-pair condition order differs");
            require(first.index_path_prefix == source.index_path_prefix &&
                        second.index_path_prefix == source.index_path_prefix &&
                        first.disk_index_file == source.disk_index_file && second.disk_index_file == source.disk_index_file &&
                        first.layout_map_file == source.layout_map_file && second.layout_map_file == source.layout_map_file &&
                        first.query_file == source.query_file && second.query_file == source.query_file &&
                        first.gt_file == source.gt_file && second.gt_file == source.gt_file &&
                        first.query_ids_file == source.query_ids_file && second.query_ids_file == source.query_ids_file,
                    "formal helper pair changed a retained input");
            require(paired_results.insert(first.result_path).second && paired_results.insert(second.result_path).second,
                    "formal helper-pair result prefix is not unique");
        }
        require(paired_results.size() == 12, "formal helper pairing did not preserve 12 unique results");
        bool short_formal_pair_rejected = false;
        try
        {
            (void)diskann::make_cmmh_helper_paired_formal_cells(
                std::vector<diskann::CmmhCell>(v2_cells.begin(), v2_cells.end() - 1));
        }
        catch (const std::invalid_argument &)
        {
            short_formal_pair_rejected = true;
        }
        require(short_formal_pair_rejected, "formal helper pairing accepted a non-six-cell plan");

        const std::vector<diskann::CmmhCell> block0_cells(v2_cells.begin(), v2_cells.begin() + 3);
        diskann::validate_formal_cmmh_block0_cell_plan(block0_cells);
        const auto block0_pair = diskann::make_cmmh_helper_block0_formal_cells(block0_cells);
        require(block0_pair.size() == 6, "EXP-31 Block-0 helper pairing did not produce 6 cells");
        const std::vector<std::string> expected_block0_pair_names{
            "b0-p0-identity-helper-off",     "b0-p0-identity-helper-on",
            "b0-p1-starling-bnf-helper-off", "b0-p1-starling-bnf-helper-on",
            "b0-p2-native-margo-helper-off", "b0-p2-native-margo-helper-on",
        };
        std::set<std::string> block0_result_paths;
        for (size_t source_index = 0; source_index < block0_cells.size(); ++source_index)
        {
            const auto &source = block0_cells[source_index];
            const auto &off = block0_pair[source_index * 2];
            const auto &on = block0_pair[source_index * 2 + 1];
            require(off.name == expected_block0_pair_names[source_index * 2] &&
                        on.name == expected_block0_pair_names[source_index * 2 + 1],
                    "EXP-31 Block-0 pair is not in adjacent OFF/ON order");
            require(!diskann::cmmh_helper_pair_enabled_for_cell(off) &&
                        diskann::cmmh_helper_pair_enabled_for_cell(on),
                    "EXP-31 Block-0 pair encoded the wrong helper condition");
            require(off.index_path_prefix == source.index_path_prefix &&
                        on.index_path_prefix == source.index_path_prefix &&
                        off.disk_index_file == source.disk_index_file && on.disk_index_file == source.disk_index_file &&
                        off.layout_map_file == source.layout_map_file && on.layout_map_file == source.layout_map_file &&
                        off.query_file == source.query_file && on.query_file == source.query_file &&
                        off.gt_file == source.gt_file && on.gt_file == source.gt_file &&
                        off.query_ids_file == source.query_ids_file && on.query_ids_file == source.query_ids_file,
                    "EXP-31 Block-0 pair changed a retained input");
            require(block0_result_paths.insert(off.result_path).second &&
                        block0_result_paths.insert(on.result_path).second,
                    "EXP-31 Block-0 pairing reused a result prefix");
        }
        require(block0_result_paths.size() == 6, "EXP-31 Block-0 pairing did not preserve six unique results");

        const auto block0_plan_rejects = [](const std::vector<diskann::CmmhCell> &candidate) {
            try
            {
                diskann::validate_formal_cmmh_block0_cell_plan(candidate);
            }
            catch (const std::invalid_argument &)
            {
                return true;
            }
            return false;
        };
        auto short_block0 = block0_cells;
        short_block0.pop_back();
        require(block0_plan_rejects(short_block0), "EXP-31 accepted fewer than three base cells");
        auto long_block0 = block0_cells;
        long_block0.push_back(v2_cells[3]);
        require(block0_plan_rejects(long_block0), "EXP-31 accepted more than three base cells");
        auto reordered_block0 = block0_cells;
        std::swap(reordered_block0[0], reordered_block0[1]);
        require(block0_plan_rejects(reordered_block0), "EXP-31 accepted a reordered layout plan");
        auto wrong_block0_name = block0_cells;
        wrong_block0_name[2].name = "b1-p0-native-margo";
        require(block0_plan_rejects(wrong_block0_name), "EXP-31 accepted a non-Block-0 cell name");
        auto implicit_block0_map = block0_cells;
        implicit_block0_map[0].layout_map_file.clear();
        require(block0_plan_rejects(implicit_block0_map), "EXP-31 accepted an implicit identity map");
        auto split_block0_query = block0_cells;
        split_block0_query[1].query_file = "/query/not-block0.bin";
        require(block0_plan_rejects(split_block0_query), "EXP-31 accepted different queries within Block 0");
        auto duplicate_block0_layout = block0_cells;
        duplicate_block0_layout[2].disk_index_file = duplicate_block0_layout[1].disk_index_file;
        duplicate_block0_layout[2].layout_map_file = duplicate_block0_layout[1].layout_map_file;
        require(block0_plan_rejects(duplicate_block0_layout), "EXP-31 accepted a duplicate disk/map layout pair");
        bool wrong_block0_pair_count_rejected = false;
        try
        {
            (void)diskann::make_cmmh_helper_block0_formal_cells(short_block0);
        }
        catch (const std::invalid_argument &)
        {
            wrong_block0_pair_count_rejected = true;
        }
        require(wrong_block0_pair_count_rejected, "EXP-31 pairing accepted a non-three-cell plan");

        const auto block0_range = diskann::validate_formal_cmmh_block0_start_ordinal(0, block0_cells.size());
        require(block0_range.start_ordinal == 0 && block0_range.cell_count == 3,
                "EXP-31 Block-0 one-shot range differs");
        for (const uint32_t invalid_start : {1U, 2U, 3U})
        {
            bool rejected_start = false;
            try
            {
                (void)diskann::validate_formal_cmmh_block0_start_ordinal(invalid_start, block0_cells.size());
            }
            catch (const std::invalid_argument &)
            {
                rejected_start = true;
            }
            require(rejected_start, "EXP-31 accepted a nonzero start ordinal");
        }

        const auto full_range = diskann::validate_formal_cmmh_start_ordinal(0, v2_cells.size());
        require(full_range.start_ordinal == 0 && full_range.cell_count == 6,
                "formal default did not select the full plan");
        for (const uint32_t invalid_start : {1U, 2U, 3U, 4U, 5U, 6U, 9U})
        {
            bool rejected_start = false;
            try
            {
                (void)diskann::validate_formal_cmmh_start_ordinal(invalid_start, v2_cells.size());
            }
            catch (const std::invalid_argument &)
            {
                rejected_start = true;
            }
            require(rejected_start, "formal one-shot run accepted a nonzero start ordinal");
        }
        bool nonformal_count_rejected = false;
        try
        {
            (void)diskann::validate_formal_cmmh_start_ordinal(0, 9);
        }
        catch (const std::invalid_argument &)
        {
            nonformal_count_rejected = true;
        }
        require(nonformal_count_rejected, "formal run accepted a non-6-cell plan");

        const auto formal_plan_rejects = [](const std::vector<diskann::CmmhCell> &candidate) {
            try
            {
                diskann::validate_formal_cmmh_cell_plan(candidate);
            }
            catch (const std::invalid_argument &)
            {
                return true;
            }
            return false;
        };

        auto imbalanced_orders = v2_cells;
        const char *layout_names[3] = {"identity", "starling-bnf", "native-margo"};
        for (size_t position = 0; position < 3; ++position)
        {
            imbalanced_orders[3 + position].name =
                "b1-p" + std::to_string(position) + "-" + layout_names[position];
            imbalanced_orders[3 + position].disk_index_file = v2_cells[position].disk_index_file;
            imbalanced_orders[3 + position].layout_map_file = v2_cells[position].layout_map_file;
        }
        require(formal_plan_rejects(imbalanced_orders),
                "formal validator accepted a duplicate order instead of forward/reverse counterbalancing");

        auto wrong_layout_pair = v2_cells;
        wrong_layout_pair[5].layout_map_file = "/layout/not-reference.map";
        require(formal_plan_rejects(wrong_layout_pair), "formal validator accepted a different disk/map pair");

        auto wrong_layout_name = v2_cells;
        wrong_layout_name[0].name = "b0-p0-legacy-layout";
        require(formal_plan_rejects(wrong_layout_name),
                "formal validator accepted a layout outside identity|starling-bnf|native-margo");

        auto wrong_position_name = v2_cells;
        wrong_position_name[0].name = "b0-p1-identity";
        require(formal_plan_rejects(wrong_position_name), "formal validator accepted a wrong block/position name");

        auto mislabeled_artifact = v2_cells;
        std::swap(mislabeled_artifact[3].disk_index_file, mislabeled_artifact[4].disk_index_file);
        std::swap(mislabeled_artifact[3].layout_map_file, mislabeled_artifact[4].layout_map_file);
        require(formal_plan_rejects(mislabeled_artifact), "formal validator accepted a layout name/artifact mismatch");

        auto implicit_map = v2_cells;
        implicit_map[0].layout_map_file.clear();
        require(formal_plan_rejects(implicit_map), "formal validator accepted an implicit identity map");

        auto short_plan = v2_cells;
        short_plan.pop_back();
        require(formal_plan_rejects(short_plan), "formal validator accepted fewer than 6 cells");

        auto split_pq_prefix = v2_cells;
        split_pq_prefix[5].index_path_prefix = "/different-pq-prefix";
        require(formal_plan_rejects(split_pq_prefix), "formal validator accepted multiple PQ prefixes");

        auto duplicate_query = v2_cells;
        duplicate_query[3].query_file = duplicate_query[0].query_file;
        duplicate_query[4].query_file = duplicate_query[0].query_file;
        duplicate_query[5].query_file = duplicate_query[0].query_file;
        require(formal_plan_rejects(duplicate_query), "formal validator accepted a query path reused across blocks");

        auto duplicate_gt = v2_cells;
        duplicate_gt[3].gt_file = duplicate_gt[0].gt_file;
        duplicate_gt[4].gt_file = duplicate_gt[0].gt_file;
        duplicate_gt[5].gt_file = duplicate_gt[0].gt_file;
        require(formal_plan_rejects(duplicate_gt), "formal validator accepted a GT path reused across blocks");

        auto duplicate_ids = v2_cells;
        duplicate_ids[3].query_ids_file = duplicate_ids[0].query_ids_file;
        duplicate_ids[4].query_ids_file = duplicate_ids[0].query_ids_file;
        duplicate_ids[5].query_ids_file = duplicate_ids[0].query_ids_file;
        require(formal_plan_rejects(duplicate_ids), "formal validator accepted an ID path reused across blocks");

        auto split_block_inputs = v2_cells;
        split_block_inputs[1].query_file = "/query/not-shared.bin";
        require(formal_plan_rejects(split_block_inputs), "formal validator accepted inputs not shared within a block");

        const auto exp28_rejects = [](uint32_t recall_at, const std::vector<uint32_t> &search_list, uint32_t beamwidth,
                                      uint32_t num_threads, int numa_node, uint32_t search_io_limit,
                                      bool use_reorder_data) {
            try
            {
                diskann::validate_formal_cmmh_exp28_runtime(recall_at, search_list, beamwidth, num_threads, numa_node,
                                                            search_io_limit, use_reorder_data);
            }
            catch (const std::invalid_argument &)
            {
                return true;
            }
            return false;
        };
        constexpr uint32_t unlimited_io = std::numeric_limits<uint32_t>::max();
        const std::vector<uint32_t> exp28_l{50, 100, 150, 200, 250, 300, 350, 400};
        diskann::validate_formal_cmmh_exp28_runtime(10, exp28_l, 4, 8, 1, unlimited_io, false);
        require(diskann::format_cmmh_search_list_csv(exp28_l) == "50,100,150,200,250,300,350,400",
                "EXP-28 full-vector search-list provenance mismatch");
        bool empty_search_list_rejected = false;
        try
        {
            (void)diskann::format_cmmh_search_list_csv({});
        }
        catch (const std::invalid_argument &)
        {
            empty_search_list_rejected = true;
        }
        require(empty_search_list_rejected, "empty search-list provenance was accepted");
        require(exp28_rejects(9, exp28_l, 4, 8, 1, unlimited_io, false), "EXP-28 accepted K != 10");
        require(exp28_rejects(10, {50, 100, 150, 200, 250, 300, 350}, 4, 8, 1, unlimited_io, false),
                "EXP-28 accepted a missing L");
        require(exp28_rejects(10, {50, 100, 150, 200, 250, 300, 400, 350}, 4, 8, 1, unlimited_io, false),
                "EXP-28 accepted reordered L values");
        require(exp28_rejects(10, {50, 100, 150, 200, 250, 300, 300, 400}, 4, 8, 1, unlimited_io, false),
                "EXP-28 accepted a duplicate L value");
        require(exp28_rejects(10, {50, 100, 150, 200, 250, 300, 350, 400, 450}, 4, 8, 1, unlimited_io, false),
                "EXP-28 accepted an extra L");
        require(exp28_rejects(10, exp28_l, 3, 8, 1, unlimited_io, false), "EXP-28 accepted W != 4");
        require(exp28_rejects(10, exp28_l, 4, 7, 1, unlimited_io, false), "EXP-28 accepted T != 8");
        require(exp28_rejects(10, exp28_l, 4, 8, 2, unlimited_io, false), "EXP-28 accepted NUMA node != 1");
        require(exp28_rejects(10, exp28_l, 4, 8, 1, unlimited_io - 1, false), "EXP-28 accepted a bounded I/O limit");
        require(exp28_rejects(10, exp28_l, 4, 8, 1, unlimited_io, true), "EXP-28 accepted reorder data");

        const auto exp31_rejects = [](uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                      uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                      uint32_t search_io_limit, bool use_reorder_data, bool cpu_prefetch,
                                      bool helper_load, uint32_t helper_workers, uint32_t helper_queue_depth,
                                      uint32_t helper_lookahead) {
            try
            {
                diskann::validate_formal_cmmh_exp31_runtime(
                    recall_at, search_list, beamwidth, num_threads, numa_node, search_io_limit, use_reorder_data,
                    cpu_prefetch, helper_load, helper_workers, helper_queue_depth, helper_lookahead);
            }
            catch (const std::invalid_argument &)
            {
                return true;
            }
            return false;
        };
        diskann::validate_formal_cmmh_exp31_runtime(10, exp28_l, 4, 1, 1, unlimited_io, false, false, true, 4,
                                                    32, 4);
        diskann::validate_formal_cmmh_exp31_runtime(10, {50, 200, 400}, 4, 1, 1, unlimited_io, false, false, true,
                                                    4, 32, 4);
        require(exp31_rejects(9, exp28_l, 4, 1, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted K != 10");
        require(exp31_rejects(10, {}, 4, 1, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted an empty L sweep");
        require(exp31_rejects(10, {50, 200, 150}, 4, 1, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted a non-increasing L sweep");
        require(exp31_rejects(10, {9, 50}, 4, 1, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted L < K");
        require(exp31_rejects(10, exp28_l, 3, 1, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted W != 4");
        require(exp31_rejects(10, exp28_l, 4, 8, 1, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted T != 1");
        require(exp31_rejects(10, exp28_l, 4, 1, 2, unlimited_io, false, false, true, 4, 32, 4),
                "EXP-31 accepted NUMA node != 1");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io - 1, false, false, true, 4, 32, 4),
                "EXP-31 accepted a bounded I/O limit");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, true, false, true, 4, 32, 4),
                "EXP-31 accepted reorder data");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, false, true, true, 4, 32, 4),
                "EXP-31 accepted CPU software prefetch");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, false, false, false, 0, 0, 0),
                "EXP-31 accepted disabled helper load");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, false, false, true, 2, 32, 4),
                "EXP-31 accepted two helper workers");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, false, false, true, 4, 31, 4),
                "EXP-31 accepted queue depth != 32");
        require(exp31_rejects(10, exp28_l, 4, 1, 1, unlimited_io, false, false, true, 4, 32, 3),
                "EXP-31 accepted lookahead != 4");

        {
            std::ofstream out(pattern, std::ios::trunc);
            out << "CMMH_CELL_PLAN_V2\n"
                << "identity\t/prefix\t/index\t<identity>\t/result/none\t/query.bin\t<none>\t<row-index>\n";
        }
        const auto v2_sentinels = diskann::load_cmmh_cell_plan(pattern);
        require(v2_sentinels[0].gt_file.empty(), "<none> ground truth was not normalized");
        require(v2_sentinels[0].query_ids_file.empty(), "<row-index> IDs were not normalized");

        {
            std::ofstream out(pattern, std::ios::trunc);
            out << "CMMH_CELL_PLAN_V2\n"
                << "one\t/prefix\t/index\t<identity>\t/result/same\t/query\t<none>\t<row-index>\n"
                << "two\t/prefix\t/index\t<identity>\t/result/same\t/query\t<none>\t<row-index>\n";
        }
        bool duplicate_result_rejected = false;
        try
        {
            (void)diskann::load_cmmh_cell_plan(pattern);
        }
        catch (const std::invalid_argument &)
        {
            duplicate_result_rejected = true;
        }
        require(duplicate_result_rejected, "duplicate result prefix was accepted");

        std::istringstream go("GO starling\n");
        std::ostringstream output;

        std::istringstream stage_ack("STAGE_ACK starling\n");
        diskann::cmmh_staged_ack_gate("starling", stage_ack, output);
        require(output.str().find(
                    "CMMH_STAGED cell=starling expected_ack=\"STAGE_ACK starling\" wait_for_ack=1\n") !=
                    std::string::npos,
                "exact first-stage marker missing");
        require(output.str().find("CMMH_STAGE_ACK cell=starling source=controller") != std::string::npos,
                "first-stage ACK record missing");

        diskann::cmmh_ready_go_gate("starling", true, go, output);
        require(output.str().find("CMMH_READY cell=starling") != std::string::npos, "READY missing");
        require(output.str().find("source=controller") != std::string::npos, "controller GO missing");

        std::istringstream go_l("GO_L starling 250\n");
        diskann::cmmh_l_ready_go_gate("starling", 250, true, go_l, output);
        require(
            output.str().find("CMMH_L_READY cell=starling l=250 expected_go=\"GO_L starling 250\" wait_for_go=1\n") !=
                std::string::npos,
            "exact per-L READY marker missing");
        require(output.str().find("CMMH_GO_L cell=starling l=250 source=controller\n") != std::string::npos,
                "per-L controller GO record missing");

        std::istringstream ack_l("ACK_L starling 250\n");
        diskann::cmmh_l_measured_ack_gate("starling", 250, true, ack_l, output);
        require(output.str().find(
                    "CMMH_L_MEASURED cell=starling l=250 expected_ack=\"ACK_L starling 250\" wait_for_ack=1\n") !=
                    std::string::npos,
                "exact per-L MEASURED marker missing");
        require(output.str().find("CMMH_ACK_L cell=starling l=250 source=controller\n") != std::string::npos,
                "per-L controller ACK record missing");

        {
            std::istringstream unused_control;
            std::ostringstream automatic_output;
            diskann::cmmh_l_ready_go_gate("identity", 50, false, unused_control, automatic_output);
            require(automatic_output.str() ==
                        "CMMH_L_READY cell=identity l=50 expected_go=\"GO_L identity 50\" wait_for_go=0\n"
                        "CMMH_GO_L cell=identity l=50 source=automatic\n",
                    "automatic per-L READY/GO marker grammar mismatch");
        }

        {
            std::istringstream unused_control;
            std::ostringstream automatic_output;
            diskann::cmmh_l_measured_ack_gate("identity", 50, false, unused_control, automatic_output);
            require(automatic_output.str() ==
                        "CMMH_L_MEASURED cell=identity l=50 expected_ack=\"ACK_L identity 50\" wait_for_ack=0\n"
                        "CMMH_ACK_L cell=identity l=50 source=automatic\n",
                    "automatic per-L MEASURED/ACK marker grammar mismatch");
        }

        std::istringstream ack("ACK starling\n");
        diskann::cmmh_measured_ack_gate("starling", true, ack, output);
        require(output.str().find("CMMH_MEASURED cell=starling") != std::string::npos, "MEASURED missing");
        require(output.str().find("CMMH_ACK cell=starling source=controller") != std::string::npos,
                "controller ACK missing");

        std::istringstream wrong("GO identity\n");
        bool rejected = false;
        try
        {
            diskann::cmmh_ready_go_gate("starling", true, wrong, output);
        }
        catch (const std::invalid_argument &)
        {
            rejected = true;
        }
        require(rejected, "wrong-cell GO was accepted");

        std::istringstream wrong_ack("ACK identity\n");
        bool wrong_ack_rejected = false;
        try
        {
            diskann::cmmh_measured_ack_gate("starling", true, wrong_ack, output);
        }
        catch (const std::invalid_argument &)
        {
            wrong_ack_rejected = true;
        }
        require(wrong_ack_rejected, "wrong-cell ACK was accepted");

        std::istringstream wrong_l_go("GO_L starling 300\n");
        bool wrong_l_go_rejected = false;
        try
        {
            diskann::cmmh_l_ready_go_gate("starling", 250, true, wrong_l_go, output);
        }
        catch (const std::invalid_argument &)
        {
            wrong_l_go_rejected = true;
        }
        require(wrong_l_go_rejected, "wrong-L GO_L was accepted");

        std::istringstream wrong_l_ack("ACK_L identity 250\n");
        bool wrong_l_ack_rejected = false;
        try
        {
            diskann::cmmh_l_measured_ack_gate("starling", 250, true, wrong_l_ack, output);
        }
        catch (const std::invalid_argument &)
        {
            wrong_l_ack_rejected = true;
        }
        require(wrong_l_ack_rejected, "wrong-cell ACK_L was accepted");

        std::istringstream wrong_ack_l_value("ACK_L starling 300\n");
        bool wrong_ack_l_value_rejected = false;
        try
        {
            diskann::cmmh_l_measured_ack_gate("starling", 250, true, wrong_ack_l_value, output);
        }
        catch (const std::invalid_argument &)
        {
            wrong_ack_l_value_rejected = true;
        }
        require(wrong_ack_l_value_rejected, "wrong-L ACK_L was accepted");

        std::istringstream padded_l_go("GO_L starling 250 \n");
        bool padded_l_go_rejected = false;
        try
        {
            diskann::cmmh_l_ready_go_gate("starling", 250, true, padded_l_go, output);
        }
        catch (const std::invalid_argument &)
        {
            padded_l_go_rejected = true;
        }
        require(padded_l_go_rejected, "GO_L with trailing whitespace was accepted");

        std::istringstream wrong_stage_ack("STAGE_ACK identity\n");
        bool wrong_stage_ack_rejected = false;
        try
        {
            diskann::cmmh_staged_ack_gate("starling", wrong_stage_ack, output);
        }
        catch (const std::invalid_argument &)
        {
            wrong_stage_ack_rejected = true;
        }
        require(wrong_stage_ack_rejected, "wrong-cell first-stage ACK was accepted");

        std::istringstream closed_ack;
        bool closed_ack_rejected = false;
        try
        {
            diskann::cmmh_measured_ack_gate("starling", true, closed_ack, output);
        }
        catch (const std::runtime_error &)
        {
            closed_ack_rejected = true;
        }
        require(closed_ack_rejected, "closed ACK stream was accepted");

        std::istringstream closed_l_go;
        bool closed_l_go_rejected = false;
        try
        {
            diskann::cmmh_l_ready_go_gate("starling", 250, true, closed_l_go, output);
        }
        catch (const std::runtime_error &)
        {
            closed_l_go_rejected = true;
        }
        require(closed_l_go_rejected, "closed GO_L stream was accepted");

        std::istringstream closed_l_ack;
        bool closed_l_ack_rejected = false;
        try
        {
            diskann::cmmh_l_measured_ack_gate("starling", 250, true, closed_l_ack, output);
        }
        catch (const std::runtime_error &)
        {
            closed_l_ack_rejected = true;
        }
        require(closed_l_ack_rejected, "closed ACK_L stream was accepted");
    }
    catch (...)
    {
        std::remove(pattern);
        throw;
    }
    std::remove(pattern);
    return 0;
}
