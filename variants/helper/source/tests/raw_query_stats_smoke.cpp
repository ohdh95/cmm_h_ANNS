// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "raw_query_stats.h"

#include <cerrno>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace
{
void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}

std::vector<std::string> split_commas(const std::string &line)
{
    std::vector<std::string> fields;
    std::istringstream input(line);
    std::string field;
    while (std::getline(input, field, ','))
        fields.push_back(field);
    return fields;
}

std::string read_all(const std::string &path)
{
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void write_u32_le(std::ofstream &output, uint32_t value)
{
    const char bytes[4] = {static_cast<char>(value & 0xffU), static_cast<char>((value >> 8U) & 0xffU),
                           static_cast<char>((value >> 16U) & 0xffU), static_cast<char>((value >> 24U) & 0xffU)};
    output.write(bytes, sizeof(bytes));
}
} // namespace

int main()
{
    char pattern[] = "/tmp/diskann-raw-stats-XXXXXX";
    char *directory = ::mkdtemp(pattern);
    if (directory == nullptr)
        throw std::runtime_error("mkdtemp failed");
    const std::string root(directory);
    const std::string sidecar = root + "/query.ids.u32bin";
    const std::string bad_sidecar = root + "/bad.ids.u32bin";
    const std::string prefix = root + "/cell";
    const std::string final_path = diskann::raw_query_stats_path(prefix, 64);
    const std::string zero_path = diskann::raw_query_stats_path(prefix, 65);
    const std::string raw_v3_path = diskann::raw_query_stats_path(root + "/cell-v3", 64);
    const std::string raw_v3_bad_path = diskann::raw_query_stats_path(root + "/cell-v3", 65);
    const std::string ids_path = diskann::query_result_ids_path(prefix, 64);
    const std::string dists_path = diskann::query_result_dists_path(prefix, 64);

    try
    {
        {
            std::ofstream output(sidecar, std::ios::binary);
            write_u32_le(output, 2);
            write_u32_le(output, 0);
            write_u32_le(output, 1);
        }
        const auto ids = diskann::load_original_query_ids(sidecar, 3);
        require(ids == std::vector<uint32_t>({2, 0, 1}), "query-ID sidecar decode mismatch");
        diskann::require_original_query_id_permutation(ids, 3);
        bool duplicate_id_rejected = false;
        try
        {
            diskann::require_original_query_id_permutation({0, 0, 2}, 3);
        }
        catch (const std::invalid_argument &)
        {
            duplicate_id_rejected = true;
        }
        require(duplicate_id_rejected, "duplicate source-row ID was accepted");
        require(diskann::load_original_query_ids("", 3) == std::vector<uint32_t>({0, 1, 2}),
                "row-index fallback mismatch");

        diskann::QueryStats stats[3];
        for (size_t row = 0; row < 3; ++row)
        {
            stats[row].total_cycle = 1000 + row;
            stats[row].tsc_aux_start = 7;
            stats[row].tsc_aux_end = 7;
            stats[row].io_cycle = 200 + row;
            stats[row].cpu_cycle = 700 + row;
            stats[row].n_ios = static_cast<unsigned>(4 + row);
            stats[row].n_hops = static_cast<unsigned>(5 + row);
            stats[row].zero_copy_cpu1_iter_cycle[0] = 10 + row;
            stats[row].zero_copy_cpu1_iter_count[0] = 1;
        }
        diskann::TscCalibration tsc;
        tsc.hz = 2500000000.0;
        tsc.samples = 3;

        diskann::require_measurement_outputs_absent(prefix, {64}, 10);
        diskann::write_raw_query_stats_csv(final_path, "cell-0", 64, stats, 3, ids, tsc,
                                           diskann::CmmhTimingPolicy::CpuidInvariantTscV1);
        const std::string first_payload = read_all(final_path);
        std::istringstream rows(first_payload);
        std::string line;
        size_t line_count = 0;
        while (std::getline(rows, line))
        {
            if (line_count == 1)
            {
                const auto fields = split_commas(line);
                require(fields.size() == 64, "raw QueryStats CSV column count mismatch");
                require(fields[3] == "0" && fields[4] == "2", "row/source query ID mismatch");
                require(fields[9] == "1000", "raw total cycles missing");
                require(fields[21] == "4" && fields[22] == "5", "I/O or hop count missing");
            }
            ++line_count;
        }
        require(line_count == 4, "raw QueryStats CSV row count mismatch");

        const uint32_t result_ids[6] = {1, 2, 3, 4, 5, 6};
        const float result_distances[6] = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f};
        diskann::write_query_result_bins_no_replace(prefix, 64, result_ids, result_distances, 3, 2);
        require(read_all(ids_path).size() == 2 * sizeof(int32_t) + sizeof(result_ids),
                "ID result matrix size mismatch");
        require(read_all(dists_path).size() == 2 * sizeof(int32_t) + sizeof(result_distances),
                "distance result matrix size mismatch");
        const std::string first_ids_payload = read_all(ids_path);
        bool result_overwrite_rejected = false;
        try
        {
            diskann::write_query_result_bins_no_replace(prefix, 64, result_ids, result_distances, 3, 2);
        }
        catch (const std::runtime_error &)
        {
            result_overwrite_rejected = true;
        }
        require(result_overwrite_rejected, "existing result matrix was overwritten");
        require(read_all(ids_path) == first_ids_payload, "existing result matrix changed");

        bool overwrite_rejected = false;
        try
        {
            diskann::write_raw_query_stats_csv(final_path, "cell-0", 64, stats, 3, ids, tsc,
                                               diskann::CmmhTimingPolicy::CpuidInvariantTscV1);
        }
        catch (const std::runtime_error &)
        {
            overwrite_rejected = true;
        }
        require(overwrite_rejected, "existing raw QueryStats output was overwritten");
        require(read_all(final_path) == first_payload, "existing raw QueryStats output changed");

        stats[1].total_cycle = 0;
        bool zero_cycle_rejected = false;
        try
        {
            diskann::write_raw_query_stats_csv(zero_path, "cell-0", 65, stats, 3, ids, tsc,
                                               diskann::CmmhTimingPolicy::CpuidInvariantTscV1);
        }
        catch (const std::runtime_error &)
        {
            zero_cycle_rejected = true;
        }
        require(zero_cycle_rejected, "invalid zero-cycle query was accepted");
        require(::access(zero_path.c_str(), F_OK) != 0, "failed raw output was published");

        stats[1].total_cycle = 1001;
        stats[1].tsc_aux_end = 8;
        stats[1].tsc_migrated = 1;
        bool migration_rejected = false;
        try
        {
            diskann::write_raw_query_stats_csv(zero_path, "cell-0", 65, stats, 3, ids, tsc,
                                               diskann::CmmhTimingPolicy::CpuidInvariantTscV1);
        }
        catch (const std::runtime_error &)
        {
            migration_rejected = true;
        }
        require(migration_rejected, "RDTSCP AUX migration was accepted");
        require(::access(zero_path.c_str(), F_OK) != 0, "migration-invalid raw output was published");

        stats[1].tsc_aux_end = 7;
        stats[1].tsc_migrated = 0;
        for (size_t row = 0; row < 3; ++row)
        {
            stats[row].clock_error = 0;
            stats[row].monotonic_raw_start_ns = 1000000 + row * 10000;
            stats[row].monotonic_raw_end_ns = stats[row].monotonic_raw_start_ns + 5000 + row;
            stats[row].total_latency_ns = stats[row].monotonic_raw_end_ns - stats[row].monotonic_raw_start_ns;
        }
        diskann::write_raw_query_stats_csv(raw_v3_path, "cell-v3", 64, stats, 3, ids, tsc,
                                           diskann::CmmhTimingPolicy::ClockMonotonicRawPrimaryV1);
        {
            std::istringstream v3_rows(read_all(raw_v3_path));
            std::string header;
            std::string first_row;
            std::getline(v3_rows, header);
            std::getline(v3_rows, first_row);
            const auto header_fields = split_commas(header);
            const auto fields = split_commas(first_row);
            require(header_fields.size() == 64 && fields.size() == 64, "v3 CSV column count mismatch");
            require(header_fields[5] == "timing_policy" && header_fields[6] == "primary_clock",
                    "v3 primary provenance columns missing");
            require(header_fields[8] == "monotonic_raw_start_ns" && header_fields[10] == "total_latency_ns" &&
                        header_fields[11] == "total_latency_us",
                    "v3 raw-nanosecond columns missing");
            require(fields[0] == "cmmh-query-stats/v3" &&
                        fields[5] == "clock-monotonic-raw-primary-v1" && fields[6] == "CLOCK_MONOTONIC_RAW",
                    "v3 primary clock row provenance mismatch");
            require(fields[10] == "5000" && fields[11] == "5", "v3 latency is not raw-nanosecond-derived");
            require(header.find("io_latency_us") == std::string::npos &&
                        header.find("cpu_latency_us") == std::string::npos &&
                        header.find("reported_total_us") == std::string::npos,
                    "v3 retained a forbidden cycle/reported microsecond field");
        }

        stats[1].clock_error = EIO;
        bool raw_clock_error_rejected = false;
        try
        {
            diskann::write_raw_query_stats_csv(raw_v3_bad_path, "cell-v3", 65, stats, 3, ids, tsc,
                                               diskann::CmmhTimingPolicy::ClockMonotonicRawPrimaryV1);
        }
        catch (const std::runtime_error &)
        {
            raw_clock_error_rejected = true;
        }
        require(raw_clock_error_rejected, "v3 accepted a recorded CLOCK_MONOTONIC_RAW failure");
        require(::access(raw_v3_bad_path.c_str(), F_OK) != 0, "clock-invalid v3 output was published");

        {
            std::ofstream output(bad_sidecar, std::ios::binary);
            write_u32_le(output, 1);
        }
        bool bad_sidecar_rejected = false;
        try
        {
            (void)diskann::load_original_query_ids(bad_sidecar, 3);
        }
        catch (const std::invalid_argument &)
        {
            bad_sidecar_rejected = true;
        }
        require(bad_sidecar_rejected, "short query-ID sidecar was accepted");
    }
    catch (...)
    {
        std::remove(final_path.c_str());
        std::remove(zero_path.c_str());
        std::remove(raw_v3_path.c_str());
        std::remove(raw_v3_bad_path.c_str());
        std::remove(ids_path.c_str());
        std::remove(dists_path.c_str());
        std::remove(sidecar.c_str());
        std::remove(bad_sidecar.c_str());
        ::rmdir(root.c_str());
        throw;
    }

    std::remove(final_path.c_str());
    std::remove(zero_path.c_str());
    std::remove(raw_v3_path.c_str());
    std::remove(raw_v3_bad_path.c_str());
    std::remove(ids_path.c_str());
    std::remove(dists_path.c_str());
    std::remove(sidecar.c_str());
    std::remove(bad_sidecar.c_str());
    ::rmdir(root.c_str());
    return 0;
}
