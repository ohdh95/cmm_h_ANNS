// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_cell_protocol.h"

#include <fstream>
#include <array>
#include <algorithm>
#include <limits>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace diskann
{

std::vector<CmmhCell> make_cmmh_helper_pair_cells(const CmmhCell &source)
{
    if (source.index_path_prefix.empty() || source.disk_index_file.empty() || source.result_path.empty() ||
        source.query_file.empty())
        throw std::invalid_argument("EXP-30 helper pair requires complete single-cell paths");
    CmmhCell off = source;
    CmmhCell on = source;
    off.name = "helper-off";
    off.result_path += "_off";
    on.name = "helper-on";
    on.result_path += "_on";
    return {off, on};
}

std::vector<CmmhCell> make_cmmh_helper_paired_formal_cells(const std::vector<CmmhCell> &sources)
{
    if (sources.size() != 6)
        throw std::invalid_argument("EXP-30 formal helper pairing requires the validated six-cell EXP-28 plan");

    std::vector<CmmhCell> paired;
    paired.reserve(sources.size() * 2);
    for (const auto &source : sources)
    {
        if (source.name.empty() || source.index_path_prefix.empty() || source.disk_index_file.empty() ||
            source.layout_map_file.empty() || source.result_path.empty() || source.query_file.empty() ||
            source.gt_file.empty() || source.query_ids_file.empty())
            throw std::invalid_argument("EXP-30 formal helper pairing requires complete EXP-28 cell fields");

        auto derived = make_cmmh_helper_pair_cells(source);
        derived[0].name = source.name + "-helper-off";
        derived[0].result_path = source.result_path + "-helper-off";
        derived[1].name = source.name + "-helper-on";
        derived[1].result_path = source.result_path + "-helper-on";

        // Counterbalance the helper-condition order without changing the
        // already validated EXP-28 layout order: block 0 is OFF->ON and
        // block 1 is ON->OFF.
        const bool reverse_condition_order = paired.size() >= 6;
        if (reverse_condition_order)
            std::swap(derived[0], derived[1]);
        paired.push_back(std::move(derived[0]));
        paired.push_back(std::move(derived[1]));
    }
    return paired;
}

std::vector<CmmhCell> make_cmmh_helper_block0_formal_cells(const std::vector<CmmhCell> &sources)
{
    if (sources.size() != 3)
        throw std::invalid_argument("EXP-31 Block-0 helper pairing requires exactly three validated base cells");

    std::vector<CmmhCell> paired;
    paired.reserve(sources.size() * 2);
    for (const auto &source : sources)
    {
        if (source.name.empty() || source.index_path_prefix.empty() || source.disk_index_file.empty() ||
            source.layout_map_file.empty() || source.result_path.empty() || source.query_file.empty() ||
            source.gt_file.empty() || source.query_ids_file.empty())
            throw std::invalid_argument("EXP-31 Block-0 helper pairing requires complete formal cell fields");

        auto derived = make_cmmh_helper_pair_cells(source);
        derived[0].name = source.name + "-helper-off";
        derived[0].result_path = source.result_path + "-helper-off";
        derived[1].name = source.name + "-helper-on";
        derived[1].result_path = source.result_path + "-helper-on";
        paired.push_back(std::move(derived[0]));
        paired.push_back(std::move(derived[1]));
    }
    return paired;
}

bool cmmh_helper_pair_enabled_for_cell(const CmmhCell &cell)
{
    constexpr const char *OFF_SUFFIX = "helper-off";
    constexpr const char *ON_SUFFIX = "helper-on";
    const auto has_suffix = [&](const char *suffix) {
        const size_t length = std::char_traits<char>::length(suffix);
        return cell.name.size() >= length && cell.name.compare(cell.name.size() - length, length, suffix) == 0;
    };
    const bool off = has_suffix(OFF_SUFFIX);
    const bool on = has_suffix(ON_SUFFIX);
    if (off == on)
        throw std::invalid_argument("EXP-30 helper-pair cell has no exact helper-off/helper-on suffix");
    return on;
}

CmmhCellCountProvenance make_cmmh_cell_count_provenance(size_t base_cell_count,
                                                        size_t measurement_cell_count,
                                                        bool retained_helper_pair)
{
    if (base_cell_count == 0)
        throw std::invalid_argument("CMM-H base cell count must be positive");
    if (retained_helper_pair && base_cell_count > std::numeric_limits<size_t>::max() / 2)
        throw std::overflow_error("CMM-H retained helper-pair cell count overflows size_t");
    const size_t expected_measurements = retained_helper_pair ? base_cell_count * 2 : base_cell_count;
    if (measurement_cell_count != expected_measurements)
        throw std::invalid_argument("CMM-H base/measurement cell counts violate retained-pair expansion");
    return CmmhCellCountProvenance{base_cell_count, measurement_cell_count};
}
namespace
{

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
    constexpr size_t BLOCKS = 2;
    constexpr size_t LAYOUTS = 3;
    constexpr std::array<const char *, LAYOUTS> LAYOUT_NAMES{"identity", "starling-bnf", "native-margo"};
    constexpr std::array<std::array<size_t, LAYOUTS>, BLOCKS> EXPECTED_ORDERS{
        std::array<size_t, LAYOUTS>{0, 1, 2}, std::array<size_t, LAYOUTS>{2, 1, 0}};
    if (cells.size() != BLOCKS * LAYOUTS)
        throw std::invalid_argument("Formal EXP-28 CMM-H plan must contain exactly 6 cells (2 blocks x 3 layouts)");

    using LayoutKey = std::pair<std::string, std::string>;
    std::array<LayoutKey, LAYOUTS> reference_layouts{};
    std::array<size_t, EXPECTED_ORDERS.size()> execution_order_counts{};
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
            const std::string expected_name_prefix =
                "b" + std::to_string(block) + "-p" + std::to_string(position) + "-";
            size_t layout_id = LAYOUTS;
            for (size_t candidate = 0; candidate < LAYOUTS; ++candidate)
            {
                if (cell.name == expected_name_prefix + LAYOUT_NAMES[candidate])
                {
                    layout_id = candidate;
                    break;
                }
            }
            if (layout_id == LAYOUTS)
                throw std::invalid_argument(
                    "Formal EXP-28 CMM-H cell names must be b<0-1>-p<0-2>-<identity|starling-bnf|native-margo>");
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
                reference_layouts[layout_id] = key;
            }
            else
            {
                if (reference_layouts[layout_id] != key)
                    throw std::invalid_argument(
                        "Formal EXP-28 CMM-H blocks must reuse the same identity, starling-bnf, and native-margo disk/map pairs");
            }
            order[position] = layout_id;
        }

        const auto found_order = std::find(EXPECTED_ORDERS.begin(), EXPECTED_ORDERS.end(), order);
        if (found_order == EXPECTED_ORDERS.end())
            throw std::invalid_argument(
                "Formal EXP-28 CMM-H block must contain identity, starling-bnf, and native-margo exactly once");
        ++execution_order_counts[static_cast<size_t>(std::distance(EXPECTED_ORDERS.begin(), found_order))];
    }
    if (!std::all_of(execution_order_counts.begin(), execution_order_counts.end(), [](size_t count) {
            return count == 1;
        }))
        throw std::invalid_argument(
            "Formal EXP-28 CMM-H plan requires the forward and reverse three-layout orders exactly once");
}

void validate_formal_cmmh_block0_cell_plan(const std::vector<CmmhCell> &cells)
{
    constexpr size_t LAYOUTS = 3;
    constexpr std::array<const char *, LAYOUTS> EXPECTED_NAMES{
        "b0-p0-identity", "b0-p1-starling-bnf", "b0-p2-native-margo"};
    if (cells.size() != LAYOUTS)
        throw std::invalid_argument("Formal EXP-31 CMM-H plan must contain exactly 3 Block-0 base cells");

    const CmmhCell &reference = cells.front();
    if (reference.index_path_prefix.empty() || reference.query_file.empty() || reference.gt_file.empty() ||
        reference.query_ids_file.empty())
        throw std::invalid_argument(
            "Formal EXP-31 CMM-H plan requires explicit PQ, query, GT, and source-row-ID paths");

    using LayoutKey = std::pair<std::string, std::string>;
    std::set<LayoutKey> layouts;
    std::set<std::string> result_paths;
    for (size_t position = 0; position < LAYOUTS; ++position)
    {
        const CmmhCell &cell = cells[position];
        if (cell.name != EXPECTED_NAMES[position])
            throw std::invalid_argument(
                "Formal EXP-31 CMM-H cell names/order must be b0-p0-identity, b0-p1-starling-bnf, b0-p2-native-margo");
        if (cell.index_path_prefix != reference.index_path_prefix)
            throw std::invalid_argument("Formal EXP-31 CMM-H plan must use one common PQ index prefix");
        if (cell.disk_index_file.empty() || cell.layout_map_file.empty() || cell.result_path.empty())
            throw std::invalid_argument(
                "Formal EXP-31 CMM-H plan requires explicit disk, map, and result paths for every layout");
        if (cell.query_file != reference.query_file || cell.gt_file != reference.gt_file ||
            cell.query_ids_file != reference.query_ids_file)
            throw std::invalid_argument(
                "Formal EXP-31 CMM-H cells must share the Block-0 query, GT, and source-row IDs");
        if (!layouts.emplace(cell.disk_index_file, cell.layout_map_file).second)
            throw std::invalid_argument("Formal EXP-31 CMM-H plan contains a duplicate disk/map layout pair");
        if (!result_paths.insert(cell.result_path).second)
            throw std::invalid_argument("Formal EXP-31 CMM-H plan contains a duplicate result prefix");
    }
}

CmmhActiveCellRange validate_formal_cmmh_start_ordinal(uint32_t start_ordinal, size_t full_cell_count)
{
    constexpr size_t FORMAL_CELL_COUNT = 6;
    if (full_cell_count != FORMAL_CELL_COUNT)
        throw std::invalid_argument("Formal EXP-28 CMM-H run requires a validated 6-cell plan");
    if (start_ordinal != 0)
        throw std::invalid_argument("Formal EXP-28 is one-shot and requires --cmmh_start_ordinal 0");
    return CmmhActiveCellRange{0, FORMAL_CELL_COUNT};
}

CmmhActiveCellRange validate_formal_cmmh_block0_start_ordinal(uint32_t start_ordinal, size_t full_cell_count)
{
    constexpr size_t FORMAL_BASE_CELL_COUNT = 3;
    if (full_cell_count != FORMAL_BASE_CELL_COUNT)
        throw std::invalid_argument("Formal EXP-31 CMM-H run requires a validated 3-cell Block-0 plan");
    if (start_ordinal != 0)
        throw std::invalid_argument("Formal EXP-31 is one-shot and requires --cmmh_start_ordinal 0");
    return CmmhActiveCellRange{0, FORMAL_BASE_CELL_COUNT};
}

void validate_formal_cmmh_exp28_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data)
{
    static const std::vector<uint32_t> EXP28_SEARCH_LIST{50, 100, 150, 200, 250, 300, 350, 400};
    if (recall_at != 10)
        throw std::invalid_argument("Formal EXP-28 requires --recall_at 10");
    if (search_list != EXP28_SEARCH_LIST)
        throw std::invalid_argument(
            "Formal EXP-28 requires exact ordered --search_list 50 100 150 200 250 300 350 400");
    if (beamwidth != 4)
        throw std::invalid_argument("Formal EXP-28 requires --beamwidth 4");
    if (num_threads != 8)
        throw std::invalid_argument("Formal EXP-28 requires --num_threads 8");
    if (numa_node != 1)
        throw std::invalid_argument("Formal EXP-28 requires --cmmh_numa_node 1");
    if (search_io_limit != std::numeric_limits<uint32_t>::max())
        throw std::invalid_argument("Formal EXP-28 requires --search_io_limit UINT32_MAX (4294967295)");
    if (use_reorder_data)
        throw std::invalid_argument("Formal EXP-28 requires --use_reorder_data false (omit the flag)");
}

void validate_formal_cmmh_exp31_runtime(uint32_t recall_at, const std::vector<uint32_t> &search_list,
                                        uint32_t beamwidth, uint32_t num_threads, int numa_node,
                                        uint32_t search_io_limit, bool use_reorder_data, bool cpu_prefetch,
                                        bool helper_load, uint32_t helper_workers, uint32_t helper_queue_depth,
                                        uint32_t helper_lookahead)
{
    if (recall_at != 10)
        throw std::invalid_argument("Formal EXP-31 requires --recall_at 10");
    if (search_list.empty())
        throw std::invalid_argument("Formal EXP-31 requires a non-empty ordered --search_list sweep");
    uint32_t previous = 0;
    for (const uint32_t search_l : search_list)
    {
        if (search_l < recall_at)
            throw std::invalid_argument("Formal EXP-31 requires every search L to be >= --recall_at");
        if (previous != 0 && search_l <= previous)
            throw std::invalid_argument("Formal EXP-31 requires --search_list values to be strictly increasing");
        previous = search_l;
    }
    if (beamwidth != 4)
        throw std::invalid_argument("Formal EXP-31 requires --beamwidth 4");
    if (num_threads != 1)
        throw std::invalid_argument("Formal EXP-31 requires --num_threads 1");
    if (numa_node != 1)
        throw std::invalid_argument("Formal EXP-31 requires --cmmh_numa_node 1");
    if (search_io_limit != std::numeric_limits<uint32_t>::max())
        throw std::invalid_argument("Formal EXP-31 requires --search_io_limit UINT32_MAX (4294967295)");
    if (use_reorder_data)
        throw std::invalid_argument("Formal EXP-31 requires --use_reorder_data false (omit the flag)");
    if (cpu_prefetch)
        throw std::invalid_argument("Formal EXP-31 requires --cmmh_cpu_prefetch false");
    if (!helper_load || helper_workers != 4 || helper_queue_depth != 32 || helper_lookahead != 4)
        throw std::invalid_argument(
            "Formal EXP-31 requires --cmmh_helper_load true --cmmh_helper_workers 4 "
            "--cmmh_helper_queue_depth 32 --cmmh_helper_lookahead 4");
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

} // namespace diskann
