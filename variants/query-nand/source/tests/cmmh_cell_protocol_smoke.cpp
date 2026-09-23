// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_cell_protocol.h"

#include <cstdio>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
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
            const size_t orders[6][2] = {{0, 1}, {1, 0}, {0, 1}, {1, 0}, {0, 1}, {1, 0}};
            for (size_t block = 0; block < 6; ++block)
            {
                for (size_t position = 0; position < 2; ++position)
                {
                    const size_t layout = orders[block][position];
                    const size_t cell = block * 2 + position;
                    out << "block" << block << "-layout" << layout << "\t/prefix\t/index" << layout << "\t/layout"
                        << layout << ".map\t/result/cell" << cell << "\t/query/block" << block << ".bin\t/gt/block"
                        << block << ".bin\t/query/block" << block << ".ids.u32bin\n";
                }
            }
        }
        const auto v2_cells = diskann::load_cmmh_cell_plan(pattern);
        require(v2_cells.size() == 12, "V2 did not preserve all 12 cells");
        diskann::validate_formal_cmmh_cell_plan(v2_cells);
        require(v2_cells[0].query_file == "/query/block0.bin", "V2 query mismatch");
        require(v2_cells[11].gt_file == "/gt/block5.bin", "V2 ground truth mismatch");
        require(v2_cells[11].query_ids_file == "/query/block5.ids.u32bin", "V2 query-ID mismatch");

        const auto full_range = diskann::validate_formal_cmmh_start_ordinal(0, v2_cells.size());
        require(full_range.start_ordinal == 0 && full_range.cell_count == 12,
                "formal default did not select the full plan");
        const auto suffix_range = diskann::validate_formal_cmmh_start_ordinal(8, v2_cells.size());
        require(suffix_range.start_ordinal == 8 && suffix_range.cell_count == 4,
                "formal continuation did not select ordinals 8..11");
        const auto final_block_range = diskann::validate_formal_cmmh_start_ordinal(10, v2_cells.size());
        require(final_block_range.start_ordinal == 10 && final_block_range.cell_count == 2,
                "formal continuation did not preserve the final complete block");
        for (const uint32_t invalid_start : {1U, 7U, 11U, 12U, 14U})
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
            require(rejected_start, "formal continuation accepted an invalid start ordinal");
        }
        bool nonformal_count_rejected = false;
        try
        {
            (void)diskann::validate_formal_cmmh_start_ordinal(0, 10);
        }
        catch (const std::invalid_argument &)
        {
            nonformal_count_rejected = true;
        }
        require(nonformal_count_rejected, "formal continuation accepted a non-12-cell plan");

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
        for (size_t position = 0; position < 2; ++position)
        {
            imbalanced_orders[2 + position].disk_index_file = v2_cells[position].disk_index_file;
            imbalanced_orders[2 + position].layout_map_file = v2_cells[position].layout_map_file;
        }
        require(formal_plan_rejects(imbalanced_orders), "formal validator accepted a 4/2 AB/BA order imbalance");

        auto wrong_layout_pair = v2_cells;
        wrong_layout_pair[11].layout_map_file = "/layout/not-reference.map";
        require(formal_plan_rejects(wrong_layout_pair), "formal validator accepted a different disk/map pair");

        auto implicit_map = v2_cells;
        implicit_map[0].layout_map_file.clear();
        require(formal_plan_rejects(implicit_map), "formal validator accepted an implicit identity map");

        auto short_plan = v2_cells;
        short_plan.pop_back();
        require(formal_plan_rejects(short_plan), "formal validator accepted fewer than 12 cells");

        auto duplicate_query = v2_cells;
        duplicate_query[2].query_file = duplicate_query[0].query_file;
        duplicate_query[3].query_file = duplicate_query[0].query_file;
        require(formal_plan_rejects(duplicate_query), "formal validator accepted a query path reused across blocks");

        auto duplicate_gt = v2_cells;
        duplicate_gt[2].gt_file = duplicate_gt[0].gt_file;
        duplicate_gt[3].gt_file = duplicate_gt[0].gt_file;
        require(formal_plan_rejects(duplicate_gt), "formal validator accepted a GT path reused across blocks");

        auto duplicate_ids = v2_cells;
        duplicate_ids[2].query_ids_file = duplicate_ids[0].query_ids_file;
        duplicate_ids[3].query_ids_file = duplicate_ids[0].query_ids_file;
        require(formal_plan_rejects(duplicate_ids), "formal validator accepted an ID path reused across blocks");

        auto split_block_inputs = v2_cells;
        split_block_inputs[1].query_file = "/query/not-shared.bin";
        require(formal_plan_rejects(split_block_inputs), "formal validator accepted inputs not shared within a block");

        const auto exp23_rejects = [](uint32_t recall_at, const std::vector<uint32_t> &search_list, uint32_t beamwidth,
                                      uint32_t num_threads, int numa_node, uint32_t search_io_limit,
                                      bool use_reorder_data) {
            try
            {
                diskann::validate_formal_cmmh_exp23_runtime(recall_at, search_list, beamwidth, num_threads, numa_node,
                                                            search_io_limit, use_reorder_data);
            }
            catch (const std::invalid_argument &)
            {
                return true;
            }
            return false;
        };
        constexpr uint32_t unlimited_io = std::numeric_limits<uint32_t>::max();
        const std::vector<uint32_t> exp23_l{50, 100, 150, 200, 250, 300, 350, 400};
        diskann::validate_formal_cmmh_exp23_runtime(10, exp23_l, 4, 8, 1, unlimited_io, false);
        require(diskann::format_cmmh_search_list_csv(exp23_l) == "50,100,150,200,250,300,350,400",
                "EXP-23 full-vector search-list provenance mismatch");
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
        require(exp23_rejects(9, exp23_l, 4, 8, 1, unlimited_io, false), "EXP-23 accepted K != 10");
        require(exp23_rejects(10, {50, 100, 150, 200, 250, 300, 350}, 4, 8, 1, unlimited_io, false),
                "EXP-23 accepted a missing L");
        require(exp23_rejects(10, {50, 100, 150, 200, 250, 300, 400, 350}, 4, 8, 1, unlimited_io, false),
                "EXP-23 accepted reordered L values");
        require(exp23_rejects(10, {50, 100, 150, 200, 250, 300, 300, 400}, 4, 8, 1, unlimited_io, false),
                "EXP-23 accepted a duplicate L value");
        require(exp23_rejects(10, {50, 100, 150, 200, 250, 300, 350, 400, 450}, 4, 8, 1, unlimited_io, false),
                "EXP-23 accepted an extra L");
        require(exp23_rejects(10, exp23_l, 3, 8, 1, unlimited_io, false), "EXP-23 accepted W != 4");
        require(exp23_rejects(10, exp23_l, 4, 7, 1, unlimited_io, false), "EXP-23 accepted T != 8");
        require(exp23_rejects(10, exp23_l, 4, 8, 2, unlimited_io, false), "EXP-23 accepted NUMA node != 1");
        require(exp23_rejects(10, exp23_l, 4, 8, 1, unlimited_io - 1, false), "EXP-23 accepted a bounded I/O limit");
        require(exp23_rejects(10, exp23_l, 4, 8, 1, unlimited_io, true), "EXP-23 accepted reorder data");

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

        {
            std::istringstream exp33_go("EXP33_GO_L identity 100\n");
            std::ostringstream exp33_output;
            diskann::exp33_l_ready_go_gate("identity", "ssd", 100, exp33_go, exp33_output);
            require(exp33_output.str() ==
                        "EXP33_L_READY cell=identity backend=ssd l=100 "
                        "expected_go=\"EXP33_GO_L identity 100\" wait_for_go=1\n"
                        "EXP33_GO_L cell=identity backend=ssd l=100 source=controller\n",
                    "EXP-33 READY/GO marker grammar mismatch");

            std::istringstream exp33_ack("EXP33_ACK_L identity 100\n");
            exp33_output.str("");
            exp33_output.clear();
            diskann::exp33_l_measured_ack_gate("identity", "ssd", 100, exp33_ack, exp33_output);
            require(exp33_output.str() ==
                        "EXP33_L_MEASURED cell=identity backend=ssd l=100 "
                        "expected_ack=\"EXP33_ACK_L identity 100\" wait_for_ack=1\n"
                        "EXP33_ACK_L cell=identity backend=ssd l=100 source=controller\n",
                    "EXP-33 MEASURED/ACK marker grammar mismatch");
        }

        {
            std::istringstream exp33_go("EXP33_GO_L identity 50\n");
            std::ostringstream exp33_output;
            diskann::exp33_l_ready_go_gate("identity", "cmmh", 50, exp33_go, exp33_output);
            require(exp33_output.str().find("backend=cmmh") != std::string::npos,
                    "EXP-33 CMM-H backend marker missing");
        }

        for (const std::string &invalid_backend : {std::string(""), std::string("nvme"), std::string("ssd extra")})
        {
            std::istringstream control;
            std::ostringstream exp33_output;
            bool rejected_backend = false;
            try
            {
                diskann::exp33_l_ready_go_gate("identity", invalid_backend, 50, control, exp33_output);
            }
            catch (const std::invalid_argument &)
            {
                rejected_backend = true;
            }
            require(rejected_backend, "EXP-33 gate accepted an invalid backend");
            require(exp33_output.str().empty(), "EXP-33 gate emitted READY before rejecting an invalid backend");
        }

        {
            std::istringstream control;
            std::ostringstream exp33_output;
            bool rejected_cell = false;
            try
            {
                diskann::exp33_l_ready_go_gate("identity cell", "ssd", 50, control, exp33_output);
            }
            catch (const std::invalid_argument &)
            {
                rejected_cell = true;
            }
            require(rejected_cell, "EXP-33 gate accepted an ambiguous cell token");
            require(exp33_output.str().empty(), "EXP-33 gate emitted READY before rejecting an invalid cell");
        }

        {
            std::istringstream wrong_exp33_go("GO_L identity 50\n");
            std::ostringstream exp33_output;
            bool rejected_exp33_go = false;
            try
            {
                diskann::exp33_l_ready_go_gate("identity", "ssd", 50, wrong_exp33_go, exp33_output);
            }
            catch (const std::invalid_argument &)
            {
                rejected_exp33_go = true;
            }
            require(rejected_exp33_go, "EXP-33 gate accepted the CMM-H GO_L grammar");
        }

        {
            std::istringstream wrong_exp33_ack("EXP33_ACK_L identity 100 \n");
            std::ostringstream exp33_output;
            bool rejected_exp33_ack = false;
            try
            {
                diskann::exp33_l_measured_ack_gate("identity", "ssd", 100, wrong_exp33_ack, exp33_output);
            }
            catch (const std::invalid_argument &)
            {
                rejected_exp33_ack = true;
            }
            require(rejected_exp33_ack, "EXP-33 gate accepted ACK with trailing whitespace");
        }

        {
            std::istringstream closed_exp33_control;
            std::ostringstream exp33_output;
            bool rejected_closed_exp33 = false;
            try
            {
                diskann::exp33_l_measured_ack_gate("identity", "cmmh", 50, closed_exp33_control, exp33_output);
            }
            catch (const std::runtime_error &)
            {
                rejected_closed_exp33 = true;
            }
            require(rejected_closed_exp33, "EXP-33 gate accepted a closed control stream");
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
