// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_cell_protocol.h"

#include <array>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace diskann
{
namespace
{

void validate_exp33_gate_identity(const std::string &cell_name, const std::string &backend)
{
    if (cell_name.empty() ||
        !std::all_of(cell_name.begin(), cell_name.end(), [](const unsigned char value) {
            return std::isalnum(value) != 0 || value == '-' || value == '_' || value == '.';
        }))
    {
        throw std::invalid_argument("EXP-33 I/O gate: cell name must contain only [A-Za-z0-9_.-]");
    }
    if (backend != "cmmh" && backend != "ssd")
        throw std::invalid_argument("EXP-33 I/O gate: backend must be exactly cmmh or ssd");
}

std::vector<std::string> split_tabs(const std::string &line)
{
    std::vector<std::string> fields;
    size_t begin = 0;
    while (true)
    {
        const size_t tab = line.find('\t', begin);
        fields.emplace_back(line.substr(begin, tab == std::string::npos ? tab : tab - begin));
        if (tab == std::string::npos)
        {
            return fields;
        }
        begin = tab + 1;
    }
}

} // namespace

std::vector<CmmhCell> load_cmmh_cell_plan(const std::string &path)
{
    std::ifstream input(path);
    if (!input)
    {
        throw std::invalid_argument("CMM-H cell plan: unable to open " + path);
    }
    std::string line;
    if (!std::getline(input, line) || (line != "CMMH_CELL_PLAN_V1" && line != "CMMH_CELL_PLAN_V2"))
    {
        throw std::invalid_argument("CMM-H cell plan: missing exact CMMH_CELL_PLAN_V1 or CMMH_CELL_PLAN_V2 header");
    }
    const bool version_two = line == "CMMH_CELL_PLAN_V2";

    const std::regex valid_name("^[A-Za-z0-9_.-]+$");
    std::set<std::string> names;
    std::set<std::string> result_paths;
    std::vector<CmmhCell> cells;
    size_t line_number = 1;
    while (std::getline(input, line))
    {
        ++line_number;
        if (line.empty())
        {
            throw std::invalid_argument("CMM-H cell plan: blank line at " + std::to_string(line_number));
        }
        const auto fields = split_tabs(line);
        const size_t expected_fields = version_two ? 8 : 5;
        if (fields.size() != expected_fields)
        {
            throw std::invalid_argument("CMM-H cell plan: expected " + std::to_string(expected_fields) +
                                        " tab-separated fields at line " + std::to_string(line_number));
        }
        for (const auto &field : fields)
        {
            if (field.empty())
            {
                throw std::invalid_argument("CMM-H cell plan: empty field at line " + std::to_string(line_number));
            }
        }
        if (!std::regex_match(fields[0], valid_name) || !names.insert(fields[0]).second)
        {
            throw std::invalid_argument("CMM-H cell plan: invalid or duplicate cell name at line " +
                                        std::to_string(line_number));
        }
        if (!result_paths.insert(fields[4]).second)
        {
            throw std::invalid_argument("CMM-H cell plan: duplicate result prefix at line " +
                                        std::to_string(line_number));
        }
        CmmhCell cell{fields[0],
                      fields[1],
                      fields[2],
                      fields[3] == "<identity>" ? std::string() : fields[3],
                      fields[4],
                      version_two ? fields[5] : std::string(),
                      version_two && fields[6] != "<none>" ? fields[6] : std::string(),
                      version_two && fields[7] != "<row-index>" ? fields[7] : std::string()};
        cells.emplace_back(std::move(cell));
    }
    if (!input.eof())
    {
        throw std::runtime_error("CMM-H cell plan: read failure for " + path);
    }
    if (cells.empty())
    {
        throw std::invalid_argument("CMM-H cell plan: no cells");
    }
    return cells;
}

void validate_formal_cmmh_cell_plan(const std::vector<CmmhCell> &cells)
{
    constexpr size_t BLOCKS = 6;
    constexpr size_t LAYOUTS = 2;
    constexpr size_t REPETITIONS_PER_ORDER = 3;
    if (cells.size() != BLOCKS * LAYOUTS)
        throw std::invalid_argument("Formal CMM-H plan must contain exactly 12 cells (6 blocks x 2 layouts)");

    using LayoutKey = std::pair<std::string, std::string>;
    std::array<LayoutKey, LAYOUTS> reference_layouts{};
    std::array<size_t, 2> execution_order_counts{}; // AB, BA
    std::set<std::string> query_files;
    std::set<std::string> gt_files;
    std::set<std::string> query_id_files;
    const std::string reference_prefix = cells.front().index_path_prefix;

    for (size_t block = 0; block < BLOCKS; ++block)
    {
        const CmmhCell &first = cells[block * LAYOUTS];
        if (first.query_file.empty() || first.gt_file.empty() || first.query_ids_file.empty())
            throw std::invalid_argument("Formal CMM-H plan requires explicit query, GT, and source-row IDs per cell");
        if (!query_files.insert(first.query_file).second)
            throw std::invalid_argument("Formal CMM-H plan requires one distinct query permutation path per block");
        if (!gt_files.insert(first.gt_file).second || !query_id_files.insert(first.query_ids_file).second)
            throw std::invalid_argument("Formal CMM-H plan requires distinct GT and source-row-ID paths per block");

        std::array<size_t, LAYOUTS> order{};
        std::set<LayoutKey> layouts_in_block;
        for (size_t position = 0; position < LAYOUTS; ++position)
        {
            const CmmhCell &cell = cells[block * LAYOUTS + position];
            if (cell.index_path_prefix != reference_prefix)
                throw std::invalid_argument("Formal CMM-H plan must use one common PQ index prefix");
            if (cell.query_file != first.query_file || cell.gt_file != first.gt_file ||
                cell.query_ids_file != first.query_ids_file)
                throw std::invalid_argument("Formal CMM-H block cells must share query, GT, and source-row IDs");
            if (cell.layout_map_file.empty())
                throw std::invalid_argument(
                    "Formal CMM-H plan requires an explicit map for every layout, including identity");

            const LayoutKey key{cell.disk_index_file, cell.layout_map_file};
            if (!layouts_in_block.insert(key).second)
                throw std::invalid_argument("Formal CMM-H block contains a duplicate layout");
            if (block == 0)
            {
                reference_layouts[position] = key;
                order[position] = position;
            }
            else
            {
                const auto found = std::find(reference_layouts.begin(), reference_layouts.end(), key);
                if (found == reference_layouts.end())
                    throw std::invalid_argument("Formal CMM-H blocks do not contain the same two layouts");
                order[position] = static_cast<size_t>(std::distance(reference_layouts.begin(), found));
            }
        }

        if (order == std::array<size_t, LAYOUTS>{0, 1})
            ++execution_order_counts[0];
        else if (order == std::array<size_t, LAYOUTS>{1, 0})
            ++execution_order_counts[1];
        else
            throw std::invalid_argument("Formal CMM-H block is not an AB or BA layout order");
    }
    if (execution_order_counts[0] != REPETITIONS_PER_ORDER || execution_order_counts[1] != REPETITIONS_PER_ORDER)
        throw std::invalid_argument("Formal CMM-H plan requires exactly three AB blocks and three BA blocks");
}

CmmhActiveCellRange validate_formal_cmmh_start_ordinal(uint32_t start_ordinal, size_t full_cell_count)
{
    constexpr size_t FORMAL_CELL_COUNT = 12;
    if (full_cell_count != FORMAL_CELL_COUNT)
        throw std::invalid_argument("Formal CMM-H continuation requires a validated 12-cell plan");
    if (start_ordinal >= full_cell_count)
        throw std::invalid_argument("--cmmh_start_ordinal must be less than 12");
    if ((start_ordinal % 2) != 0)
        throw std::invalid_argument("--cmmh_start_ordinal must be an even two-layout block boundary");
    return CmmhActiveCellRange{start_ordinal, full_cell_count - start_ordinal};
}

void validate_formal_cmmh_exp23_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data)
{
    static const std::vector<uint32_t> EXP23_SEARCH_LIST{50, 100, 150, 200, 250, 300, 350, 400};
    if (recall_at != 10)
        throw std::invalid_argument("Formal EXP-23 requires --recall_at 10");
    if (search_list != EXP23_SEARCH_LIST)
        throw std::invalid_argument(
            "Formal EXP-23 requires exact ordered --search_list 50 100 150 200 250 300 350 400");
    if (beamwidth != 4)
        throw std::invalid_argument("Formal EXP-23 requires --beamwidth 4");
    if (num_threads != 8)
        throw std::invalid_argument("Formal EXP-23 requires --num_threads 8");
    if (numa_node != 1)
        throw std::invalid_argument("Formal EXP-23 requires --cmmh_numa_node 1");
    if (search_io_limit != std::numeric_limits<uint32_t>::max())
        throw std::invalid_argument("Formal EXP-23 requires --search_io_limit UINT32_MAX (4294967295)");
    if (use_reorder_data)
        throw std::invalid_argument("Formal EXP-23 requires --use_reorder_data false (omit the flag)");
}

std::string format_cmmh_search_list_csv(const std::vector<uint32_t> &search_list)
{
    if (search_list.empty())
        throw std::invalid_argument("CMM-H search-list provenance requires at least one L value");
    std::ostringstream encoded;
    for (size_t index = 0; index < search_list.size(); ++index)
    {
        if (index != 0)
            encoded << ',';
        encoded << search_list[index];
    }
    return encoded.str();
}

void cmmh_ready_go_gate(const std::string &cell_name, bool wait_for_go, std::istream &control, std::ostream &output)
{
    output << "CMMH_READY cell=" << cell_name << " expected_go=GO " << cell_name
           << " wait_for_go=" << (wait_for_go ? 1 : 0) << '\n';
    output.flush();
    if (!wait_for_go)
    {
        output << "CMMH_GO cell=" << cell_name << " source=automatic\n";
        output.flush();
        return;
    }

    std::string command;
    if (!std::getline(control, command))
    {
        throw std::runtime_error("CMM-H READY/GO gate: control stream closed while waiting for " + cell_name);
    }
    const std::string expected = "GO " + cell_name;
    if (command != expected)
    {
        throw std::invalid_argument("CMM-H READY/GO gate: expected '" + expected + "', got '" + command + "'");
    }
    output << "CMMH_GO cell=" << cell_name << " source=controller\n";
    output.flush();
}

void cmmh_l_ready_go_gate(const std::string &cell_name, uint32_t search_l, bool wait_for_go, std::istream &control,
                          std::ostream &output)
{
    const std::string expected = "GO_L " + cell_name + " " + std::to_string(search_l);
    output << "CMMH_L_READY cell=" << cell_name << " l=" << search_l << " expected_go=\"" << expected
           << "\" wait_for_go=" << (wait_for_go ? 1 : 0) << '\n';
    output.flush();
    if (!wait_for_go)
    {
        output << "CMMH_GO_L cell=" << cell_name << " l=" << search_l << " source=automatic\n";
        output.flush();
        return;
    }

    std::string command;
    if (!std::getline(control, command))
        throw std::runtime_error("CMM-H L READY/GO gate: control stream closed while waiting for " + cell_name +
                                 " L=" + std::to_string(search_l));
    if (command != expected)
        throw std::invalid_argument("CMM-H L READY/GO gate: expected '" + expected + "', got '" + command + "'");
    output << "CMMH_GO_L cell=" << cell_name << " l=" << search_l << " source=controller\n";
    output.flush();
}

void cmmh_staged_ack_gate(const std::string &cell_name, std::istream &control, std::ostream &output)
{
    output << "CMMH_STAGED cell=" << cell_name << " expected_ack=\"STAGE_ACK " << cell_name
           << "\" wait_for_ack=1\n";
    output.flush();

    std::string command;
    if (!std::getline(control, command))
        throw std::runtime_error("CMM-H STAGED/ACK gate: control stream closed while waiting for " + cell_name);
    const std::string expected = "STAGE_ACK " + cell_name;
    if (command != expected)
        throw std::invalid_argument("CMM-H STAGED/ACK gate: expected '" + expected + "', got '" + command + "'");
    output << "CMMH_STAGE_ACK cell=" << cell_name << " source=controller\n";
    output.flush();
}

void cmmh_measured_ack_gate(const std::string &cell_name, bool wait_for_ack, std::istream &control,
                            std::ostream &output)
{
    output << "CMMH_MEASURED cell=" << cell_name << " expected_ack=ACK " << cell_name
           << " wait_for_ack=" << (wait_for_ack ? 1 : 0) << '\n';
    output.flush();
    if (!wait_for_ack)
    {
        output << "CMMH_ACK cell=" << cell_name << " source=automatic\n";
        output.flush();
        return;
    }

    std::string command;
    if (!std::getline(control, command))
    {
        throw std::runtime_error("CMM-H MEASURED/ACK gate: control stream closed while waiting for " + cell_name);
    }
    const std::string expected = "ACK " + cell_name;
    if (command != expected)
    {
        throw std::invalid_argument("CMM-H MEASURED/ACK gate: expected '" + expected + "', got '" + command + "'");
    }
    output << "CMMH_ACK cell=" << cell_name << " source=controller\n";
    output.flush();
}

void cmmh_l_measured_ack_gate(const std::string &cell_name, uint32_t search_l, bool wait_for_ack, std::istream &control,
                              std::ostream &output)
{
    const std::string expected = "ACK_L " + cell_name + " " + std::to_string(search_l);
    output << "CMMH_L_MEASURED cell=" << cell_name << " l=" << search_l << " expected_ack=\"" << expected
           << "\" wait_for_ack=" << (wait_for_ack ? 1 : 0) << '\n';
    output.flush();
    if (!wait_for_ack)
    {
        output << "CMMH_ACK_L cell=" << cell_name << " l=" << search_l << " source=automatic\n";
        output.flush();
        return;
    }

    std::string command;
    if (!std::getline(control, command))
        throw std::runtime_error("CMM-H L MEASURED/ACK gate: control stream closed while waiting for " + cell_name +
                                 " L=" + std::to_string(search_l));
    if (command != expected)
        throw std::invalid_argument("CMM-H L MEASURED/ACK gate: expected '" + expected + "', got '" + command + "'");
    output << "CMMH_ACK_L cell=" << cell_name << " l=" << search_l << " source=controller\n";
    output.flush();
}

void exp33_l_ready_go_gate(const std::string &cell_name, const std::string &backend, uint32_t search_l,
                           std::istream &control, std::ostream &output, uint32_t beamwidth)
{
    validate_exp33_gate_identity(cell_name, backend);
    const std::string expected = "EXP33_GO_L " + cell_name + " " + std::to_string(search_l);
    output << "EXP33_L_READY cell=" << cell_name << " backend=" << backend << " l=" << search_l
           << (beamwidth ? " w=" + std::to_string(beamwidth) : "")
           << " expected_go=\"" << expected << "\" wait_for_go=1\n";
    output.flush();

    std::string command;
    if (!std::getline(control, command))
        throw std::runtime_error("EXP-33 I/O READY/GO gate: control stream closed while waiting for " + cell_name +
                                 " L=" + std::to_string(search_l));
    if (command != expected)
        throw std::invalid_argument("EXP-33 I/O READY/GO gate: expected '" + expected + "', got '" + command + "'");
    output << "EXP33_GO_L cell=" << cell_name << " backend=" << backend << " l=" << search_l
           << (beamwidth ? " w=" + std::to_string(beamwidth) : "")
           << " source=controller\n";
    output.flush();
}

void exp33_l_measured_ack_gate(const std::string &cell_name, const std::string &backend, uint32_t search_l,
                               std::istream &control, std::ostream &output, uint32_t beamwidth)
{
    validate_exp33_gate_identity(cell_name, backend);
    const std::string expected = "EXP33_ACK_L " + cell_name + " " + std::to_string(search_l);
    output << "EXP33_L_MEASURED cell=" << cell_name << " backend=" << backend << " l=" << search_l
           << (beamwidth ? " w=" + std::to_string(beamwidth) : "")
           << " expected_ack=\"" << expected << "\" wait_for_ack=1\n";
    output.flush();

    std::string command;
    if (!std::getline(control, command))
        throw std::runtime_error("EXP-33 I/O MEASURED/ACK gate: control stream closed while waiting for " + cell_name +
                                 " L=" + std::to_string(search_l));
    if (command != expected)
        throw std::invalid_argument("EXP-33 I/O MEASURED/ACK gate: expected '" + expected + "', got '" + command +
                                    "'");
    output << "EXP33_ACK_L cell=" << cell_name << " backend=" << backend << " l=" << search_l
           << (beamwidth ? " w=" + std::to_string(beamwidth) : "")
           << " source=controller\n";
    output.flush();
}

} // namespace diskann
