// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "raw_query_stats.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace diskann
{
namespace
{

std::atomic<uint64_t> temporary_counter{0};

std::string errno_message(const std::string &operation, const std::string &path)
{
    return "RawQueryStats: " + operation + " " + path + ": " + std::strerror(errno);
}

class ScopedFd
{
  public:
    explicit ScopedFd(int fd = -1) : fd_(fd)
    {
    }
    ~ScopedFd()
    {
        if (fd_ >= 0)
            ::close(fd_);
    }
    int get() const noexcept
    {
        return fd_;
    }
    void close_checked(const std::string &path)
    {
        if (fd_ >= 0 && ::close(fd_) != 0)
        {
            fd_ = -1;
            throw std::runtime_error(errno_message("close failed for", path));
        }
        fd_ = -1;
    }

  private:
    int fd_;
};

class TemporaryPath
{
  public:
    explicit TemporaryPath(std::string path) : path_(std::move(path))
    {
    }
    ~TemporaryPath()
    {
        if (!published_)
            ::unlink(path_.c_str());
    }
    const std::string &path() const noexcept
    {
        return path_;
    }
    void published() noexcept
    {
        published_ = true;
    }

  private:
    std::string path_;
    bool published_ = false;
};

void require_path_absent(const std::string &path)
{
    struct stat status
    {
    };
    if (::lstat(path.c_str(), &status) == 0)
        throw std::runtime_error("RawQueryStats: refusing to overwrite existing path: " + path);
    if (errno != ENOENT)
        throw std::runtime_error(errno_message("lstat failed for", path));
}

void require_output_parent_ready(const std::string &path)
{
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (parent.empty())
        parent = ".";
    struct stat status
    {
    };
    if (::stat(parent.c_str(), &status) != 0)
        throw std::runtime_error(errno_message("unable to stat output directory", parent.string()));
    if (!S_ISDIR(status.st_mode))
        throw std::invalid_argument("RawQueryStats: output parent is not a directory: " + parent.string());
    if (::access(parent.c_str(), W_OK | X_OK) != 0)
        throw std::runtime_error(errno_message("output directory is not writable/searchable", parent.string()));
}

void write_all(int fd, const std::string &data, const std::string &path)
{
    size_t offset = 0;
    while (offset < data.size())
    {
        const ssize_t written = ::write(fd, data.data() + offset, data.size() - offset);
        if (written < 0)
        {
            if (errno == EINTR)
                continue;
            throw std::runtime_error(errno_message("write failed for", path));
        }
        if (written == 0)
            throw std::runtime_error("RawQueryStats: zero-byte write for " + path);
        offset += static_cast<size_t>(written);
    }
}

size_t count_newlines(const std::string &path)
{
    const int raw_fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (raw_fd < 0)
        throw std::runtime_error(errno_message("unable to reopen", path));
    ScopedFd fd(raw_fd);
    std::array<char, 1024U * 1024U> buffer{};
    size_t lines = 0;
    while (true)
    {
        const ssize_t got = ::read(fd.get(), buffer.data(), buffer.size());
        if (got < 0)
        {
            if (errno == EINTR)
                continue;
            throw std::runtime_error(errno_message("verification read failed for", path));
        }
        if (got == 0)
            break;
        for (ssize_t index = 0; index < got; ++index)
            if (buffer[static_cast<size_t>(index)] == '\n')
                ++lines;
    }
    return lines;
}

void fsync_parent_directory(const std::string &path)
{
    std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (parent.empty())
        parent = ".";
    const int raw_fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (raw_fd < 0)
        throw std::runtime_error(errno_message("unable to open parent directory", parent.string()));
    ScopedFd fd(raw_fd);
    if (::fsync(fd.get()) != 0)
        throw std::runtime_error(errno_message("parent directory fsync failed for", parent.string()));
}

uint32_t decode_u32_le(const unsigned char *bytes)
{
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

void append_iteration_fields(std::ostringstream &output, const unsigned long long *values)
{
    for (size_t index = 0; index < 5; ++index)
        output << ',' << values[index];
}

template <typename T>
void write_diskann_bin_no_replace(const std::string &final_path, const T *values, size_t row_count, size_t dimensions)
{
    if (values == nullptr || row_count == 0 || dimensions == 0 ||
        row_count > static_cast<size_t>(std::numeric_limits<int32_t>::max()) ||
        dimensions > static_cast<size_t>(std::numeric_limits<int32_t>::max()))
    {
        throw std::invalid_argument("RawQueryStats: invalid result matrix geometry for " + final_path);
    }
    if (row_count > (std::numeric_limits<size_t>::max() - 2 * sizeof(int32_t)) / dimensions / sizeof(T))
        throw std::overflow_error("RawQueryStats: result matrix size overflow for " + final_path);

    require_output_parent_ready(final_path);
    require_path_absent(final_path);
    const size_t value_bytes = row_count * dimensions * sizeof(T);
    std::string payload(2 * sizeof(int32_t) + value_bytes, '\0');
    const int32_t rows_i32 = static_cast<int32_t>(row_count);
    const int32_t dimensions_i32 = static_cast<int32_t>(dimensions);
    std::memcpy(payload.data(), &rows_i32, sizeof(rows_i32));
    std::memcpy(payload.data() + sizeof(rows_i32), &dimensions_i32, sizeof(dimensions_i32));
    std::memcpy(payload.data() + 2 * sizeof(int32_t), values, value_bytes);

    const uint64_t unique = temporary_counter.fetch_add(1, std::memory_order_relaxed);
    TemporaryPath temporary(final_path + ".tmp." + std::to_string(static_cast<long long>(::getpid())) + "." +
                            std::to_string(unique));
    const int raw_fd = ::open(temporary.path().c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (raw_fd < 0)
        throw std::runtime_error(errno_message("unable to create temporary file", temporary.path()));
    ScopedFd fd(raw_fd);
    write_all(fd.get(), payload, temporary.path());
    if (::fsync(fd.get()) != 0)
        throw std::runtime_error(errno_message("fsync failed for", temporary.path()));
    fd.close_checked(temporary.path());

    struct stat status
    {
    };
    if (::stat(temporary.path().c_str(), &status) != 0 || status.st_size < 0 ||
        static_cast<size_t>(status.st_size) != payload.size())
        throw std::runtime_error("RawQueryStats: result matrix size verification failed for " + temporary.path());
    const int verify_fd = ::open(temporary.path().c_str(), O_RDONLY | O_CLOEXEC);
    if (verify_fd < 0)
        throw std::runtime_error(errno_message("unable to verify", temporary.path()));
    ScopedFd verifier(verify_fd);
    int32_t verified_header[2] = {0, 0};
    const ssize_t header_bytes = ::pread(verifier.get(), verified_header, sizeof(verified_header), 0);
    if (header_bytes != static_cast<ssize_t>(sizeof(verified_header)) || verified_header[0] != rows_i32 ||
        verified_header[1] != dimensions_i32)
        throw std::runtime_error("RawQueryStats: result matrix header verification failed for " + temporary.path());

    if (::link(temporary.path().c_str(), final_path.c_str()) != 0)
        throw std::runtime_error(errno_message("no-replace publication failed for", final_path));
    if (::unlink(temporary.path().c_str()) != 0)
        throw std::runtime_error(errno_message("temporary unlink failed for", temporary.path()));
    temporary.published();
    fsync_parent_directory(final_path);
}

} // namespace

std::vector<uint32_t> load_original_query_ids(const std::string &sidecar_path, size_t expected_rows)
{
    if (expected_rows > std::numeric_limits<uint32_t>::max())
        throw std::length_error("RawQueryStats: query row count exceeds uint32 source IDs");
    std::vector<uint32_t> ids(expected_rows);
    if (sidecar_path.empty())
    {
        for (size_t row = 0; row < expected_rows; ++row)
            ids[row] = static_cast<uint32_t>(row);
        return ids;
    }

    std::ifstream input(sidecar_path, std::ios::binary);
    if (!input)
        throw std::invalid_argument("RawQueryStats: unable to open query-ID sidecar: " + sidecar_path);
    input.seekg(0, std::ios::end);
    const std::streampos end = input.tellg();
    const uint64_t expected_bytes = static_cast<uint64_t>(expected_rows) * sizeof(uint32_t);
    if (end < 0 || static_cast<uint64_t>(end) != expected_bytes)
    {
        std::ostringstream message;
        message << "RawQueryStats: query-ID sidecar must have exactly " << expected_bytes << " bytes";
        throw std::invalid_argument(message.str());
    }
    input.seekg(0, std::ios::beg);
    std::array<unsigned char, 4U * 4096U> buffer{};
    size_t decoded = 0;
    while (decoded < expected_rows)
    {
        const size_t entries = std::min<size_t>(4096U, expected_rows - decoded);
        const size_t bytes = entries * sizeof(uint32_t);
        input.read(reinterpret_cast<char *>(buffer.data()), static_cast<std::streamsize>(bytes));
        if (static_cast<size_t>(input.gcount()) != bytes)
            throw std::runtime_error("RawQueryStats: short read in query-ID sidecar");
        for (size_t index = 0; index < entries; ++index)
            ids[decoded++] = decode_u32_le(buffer.data() + index * sizeof(uint32_t));
    }
    if (input.peek() != std::char_traits<char>::eof())
        throw std::runtime_error("RawQueryStats: trailing bytes in query-ID sidecar");
    return ids;
}

void require_original_query_id_permutation(const std::vector<uint32_t> &ids, size_t expected_rows)
{
    if (ids.size() != expected_rows)
        throw std::invalid_argument("RawQueryStats: source-row ID count mismatch");
    std::vector<bool> seen(expected_rows, false);
    for (const uint32_t id : ids)
    {
        if (id >= expected_rows || seen[id])
            throw std::invalid_argument("RawQueryStats: source-row IDs are not an exact row permutation");
        seen[id] = true;
    }
}

std::string raw_query_stats_path(const std::string &result_prefix, uint32_t search_l)
{
    return result_prefix + "_" + std::to_string(search_l) + "_query_stats.csv";
}

std::string query_result_ids_path(const std::string &result_prefix, uint32_t search_l)
{
    return result_prefix + "_" + std::to_string(search_l) + "_idx_uint32.bin";
}

std::string query_result_dists_path(const std::string &result_prefix, uint32_t search_l)
{
    return result_prefix + "_" + std::to_string(search_l) + "_dists_float.bin";
}

void require_raw_query_stats_outputs_absent(const std::string &result_prefix,
                                            const std::vector<uint32_t> &search_l_values, uint32_t recall_at)
{
    std::set<std::string> paths;
    for (const uint32_t search_l : search_l_values)
    {
        if (search_l < recall_at)
            continue;
        const std::string path = raw_query_stats_path(result_prefix, search_l);
        if (!paths.insert(path).second)
            throw std::invalid_argument("RawQueryStats: duplicate L value maps to the same output: " + path);
        require_output_parent_ready(path);
        require_path_absent(path);
    }
    if (paths.empty())
        throw std::invalid_argument("RawQueryStats: no search L value is at least recall_at");
}

void require_measurement_outputs_absent(const std::string &result_prefix, const std::vector<uint32_t> &search_l_values,
                                        uint32_t recall_at)
{
    require_raw_query_stats_outputs_absent(result_prefix, search_l_values, recall_at);
    for (const uint32_t search_l : search_l_values)
    {
        if (search_l < recall_at)
            continue;
        for (const std::string &path :
             {query_result_ids_path(result_prefix, search_l), query_result_dists_path(result_prefix, search_l)})
        {
            require_output_parent_ready(path);
            require_path_absent(path);
        }
    }
}

void write_raw_query_stats_csv(const std::string &final_path, const std::string &cell_name, uint32_t search_l,
                               const QueryStats *stats, size_t row_count,
                               const std::vector<uint32_t> &original_query_ids, const TscCalibration &tsc_calibration,
                               CmmhTimingPolicy timing_policy)
{
    if (stats == nullptr || row_count == 0 || original_query_ids.size() != row_count)
        throw std::invalid_argument("RawQueryStats: stats, row count, and query IDs are inconsistent");
    require_path_absent(final_path);

    const bool raw_primary = monotonic_raw_is_primary(timing_policy);
    const double cycles_per_us = raw_primary ? 0.0 : tsc_calibration.cycles_per_microsecond();
    std::ostringstream csv;
    csv << std::setprecision(17);
    if (raw_primary)
    {
        csv << "schema,cell,l,row_index,original_query_id,timing_policy,primary_clock,clock_error,"
               "monotonic_raw_start_ns,monotonic_raw_end_ns,total_latency_ns,total_latency_us,diagnostic_tsc_hz,"
               "tsc_aux_start,tsc_aux_end,tsc_migrated,total_cycle,io_cycle,cpu_cycle,cpu_cycle1,cpu_cycle2,"
               "cpu_cycle2_1,cpu_cycle2_2,cpu_cycle3,cpu_cycle4,n_ios,n_hops,n_cmps,n_cmps_saved,n_cache_hits,"
               "n_4k,n_8k,n_12k,read_size,zc_cpu1_cycle_1,zc_cpu1_cycle_2,zc_cpu1_cycle_3,zc_cpu1_cycle_4,"
               "zc_cpu1_cycle_5plus,zc_cpu2_cycle_1,zc_cpu2_cycle_2,zc_cpu2_cycle_3,zc_cpu2_cycle_4,"
               "zc_cpu2_cycle_5plus,zc_cpu3_cycle_1,zc_cpu3_cycle_2,zc_cpu3_cycle_3,zc_cpu3_cycle_4,"
               "zc_cpu3_cycle_5plus,zc_cpu1_count_1,zc_cpu1_count_2,zc_cpu1_count_3,zc_cpu1_count_4,"
               "zc_cpu1_count_5plus,zc_cpu2_count_1,zc_cpu2_count_2,zc_cpu2_count_3,zc_cpu2_count_4,"
               "zc_cpu2_count_5plus,zc_cpu3_count_1,zc_cpu3_count_2,zc_cpu3_count_3,zc_cpu3_count_4,"
               "zc_cpu3_count_5plus\n";
    }
    else
    {
        csv << "schema,cell,l,row_index,original_query_id,tsc_hz,tsc_aux_start,tsc_aux_end,tsc_migrated,"
               "total_cycle,total_latency_us,io_cycle,io_latency_us,"
               "cpu_cycle,cpu_latency_us,cpu_cycle1,cpu_cycle2,cpu_cycle2_1,cpu_cycle2_2,cpu_cycle3,cpu_cycle4,"
               "n_ios,n_hops,n_cmps,n_cmps_saved,n_cache_hits,n_4k,n_8k,n_12k,read_size,reported_total_us,"
               "reported_io_us,reported_cpu_us,reported_cpu_us1,zc_cpu1_cycle_1,zc_cpu1_cycle_2,zc_cpu1_cycle_3,"
               "zc_cpu1_cycle_4,zc_cpu1_cycle_5plus,zc_cpu2_cycle_1,zc_cpu2_cycle_2,zc_cpu2_cycle_3,zc_cpu2_cycle_4,"
               "zc_cpu2_cycle_5plus,zc_cpu3_cycle_1,zc_cpu3_cycle_2,zc_cpu3_cycle_3,zc_cpu3_cycle_4,"
               "zc_cpu3_cycle_5plus,zc_cpu1_count_1,zc_cpu1_count_2,zc_cpu1_count_3,zc_cpu1_count_4,"
               "zc_cpu1_count_5plus,zc_cpu2_count_1,zc_cpu2_count_2,zc_cpu2_count_3,zc_cpu2_count_4,"
               "zc_cpu2_count_5plus,zc_cpu3_count_1,zc_cpu3_count_2,zc_cpu3_count_3,zc_cpu3_count_4,"
               "zc_cpu3_count_5plus\n";
    }
    for (size_t row = 0; row < row_count; ++row)
    {
        const QueryStats &value = stats[row];
        if (value.tsc_migrated != 0 || value.tsc_aux_start != value.tsc_aux_end)
            throw std::runtime_error("RawQueryStats: RDTSCP AUX migration at row " + std::to_string(row));
        if (value.total_cycle == 0)
            throw std::runtime_error("RawQueryStats: zero total_cycle at row " + std::to_string(row));
        if (raw_primary)
        {
            if (value.clock_error != 0 || value.monotonic_raw_start_ns == 0 ||
                value.monotonic_raw_end_ns <= value.monotonic_raw_start_ns || value.total_latency_ns == 0 ||
                value.total_latency_ns != value.monotonic_raw_end_ns - value.monotonic_raw_start_ns)
            {
                throw std::runtime_error("RawQueryStats: invalid CLOCK_MONOTONIC_RAW timing at row " +
                                         std::to_string(row));
            }
            csv << "cmmh-query-stats/v3," << cell_name << ',' << search_l << ',' << row << ','
                << original_query_ids[row] << ',' << cmmh_timing_policy_name(timing_policy)
                << ",CLOCK_MONOTONIC_RAW," << value.clock_error << ',' << value.monotonic_raw_start_ns << ','
                << value.monotonic_raw_end_ns << ',' << value.total_latency_ns << ','
                << static_cast<double>(value.total_latency_ns) / 1000.0 << ',' << tsc_calibration.hz << ','
                << value.tsc_aux_start << ',' << value.tsc_aux_end << ',' << value.tsc_migrated << ','
                << value.total_cycle << ',' << value.io_cycle << ',' << value.cpu_cycle << ',' << value.cpu_cycle1
                << ',' << value.cpu_cycle2 << ',' << value.cpu_cycle2_1 << ',' << value.cpu_cycle2_2 << ','
                << value.cpu_cycle3 << ',' << value.cpu_cycle4 << ',' << value.n_ios << ',' << value.n_hops << ','
                << value.n_cmps << ',' << value.n_cmps_saved << ',' << value.n_cache_hits << ',' << value.n_4k << ','
                << value.n_8k << ',' << value.n_12k << ',' << value.read_size;
        }
        else
        {
            csv << "cmmh-query-stats/v2," << cell_name << ',' << search_l << ',' << row << ','
                << original_query_ids[row] << ',' << tsc_calibration.hz << ',' << value.tsc_aux_start << ','
                << value.tsc_aux_end << ',' << value.tsc_migrated << ',' << value.total_cycle << ','
                << static_cast<double>(value.total_cycle) / cycles_per_us << ',' << value.io_cycle << ','
                << static_cast<double>(value.io_cycle) / cycles_per_us << ',' << value.cpu_cycle << ','
                << static_cast<double>(value.cpu_cycle) / cycles_per_us << ',' << value.cpu_cycle1 << ','
                << value.cpu_cycle2 << ',' << value.cpu_cycle2_1 << ',' << value.cpu_cycle2_2 << ','
                << value.cpu_cycle3 << ',' << value.cpu_cycle4 << ',' << value.n_ios << ',' << value.n_hops << ','
                << value.n_cmps << ',' << value.n_cmps_saved << ',' << value.n_cache_hits << ',' << value.n_4k << ','
                << value.n_8k << ',' << value.n_12k << ',' << value.read_size << ',' << value.total_us << ','
                << value.io_us << ',' << value.cpu_us << ',' << value.cpu_us1;
        }
        append_iteration_fields(csv, value.zero_copy_cpu1_iter_cycle);
        append_iteration_fields(csv, value.zero_copy_cpu2_iter_cycle);
        append_iteration_fields(csv, value.zero_copy_cpu3_iter_cycle);
        append_iteration_fields(csv, value.zero_copy_cpu1_iter_count);
        append_iteration_fields(csv, value.zero_copy_cpu2_iter_count);
        append_iteration_fields(csv, value.zero_copy_cpu3_iter_count);
        csv << '\n';
    }
    const std::string payload = csv.str();

    const uint64_t unique = temporary_counter.fetch_add(1, std::memory_order_relaxed);
    TemporaryPath temporary(final_path + ".tmp." + std::to_string(static_cast<long long>(::getpid())) + "." +
                            std::to_string(unique));
    const int raw_fd = ::open(temporary.path().c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (raw_fd < 0)
        throw std::runtime_error(errno_message("unable to create temporary file", temporary.path()));
    ScopedFd fd(raw_fd);
    write_all(fd.get(), payload, temporary.path());
    if (::fsync(fd.get()) != 0)
        throw std::runtime_error(errno_message("fsync failed for", temporary.path()));
    fd.close_checked(temporary.path());

    const size_t actual_lines = count_newlines(temporary.path());
    if (actual_lines != row_count + 1)
    {
        std::ostringstream message;
        message << "RawQueryStats: expected " << row_count + 1 << " CSV lines, got " << actual_lines;
        throw std::runtime_error(message.str());
    }
    if (::link(temporary.path().c_str(), final_path.c_str()) != 0)
        throw std::runtime_error(errno_message("no-replace publication failed for", final_path));
    if (::unlink(temporary.path().c_str()) != 0)
        throw std::runtime_error(errno_message("temporary unlink failed for", temporary.path()));
    temporary.published();
    fsync_parent_directory(final_path);
}

void write_query_result_bins_no_replace(const std::string &result_prefix, uint32_t search_l, const uint32_t *ids,
                                        const float *distances, size_t row_count, size_t dimensions)
{
    write_diskann_bin_no_replace(query_result_ids_path(result_prefix, search_l), ids, row_count, dimensions);
    write_diskann_bin_no_replace(query_result_dists_path(result_prefix, search_l), distances, row_count, dimensions);
}

} // namespace diskann
