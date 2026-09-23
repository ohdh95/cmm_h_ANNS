// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#ifdef _WINDOWS
#include <numeric>
#endif
#include <string>
#include <vector>

#include "distance.h"
#include "parameters.h"

namespace diskann
{
struct QueryStats
{
    // CLOCK_MONOTONIC_RAW is the sole primary latency source under the v3
    // experiment policy. clock_error is recorded instead of throwing from an
    // OpenMP worker and is checked after the parallel region.
    uint32_t clock_error = 0;
    uint64_t monotonic_raw_start_ns = 0;
    uint64_t monotonic_raw_end_ns = 0;
    uint64_t total_latency_ns = 0;

    float total_us = 0; // total time to process query in micros
    float io_us = 0;    // total time spent in IO
    float cpu_us = 0;   // total time spent in CPU
    float cpu_us1 = 0;   // total time spent in CPU

    uint32_t tsc_aux_start = 0; // RDTSCP AUX at query start
    uint32_t tsc_aux_end = 0;   // RDTSCP AUX at query end
    uint32_t tsc_migrated = 0;  // one when timing endpoints used different CPUs

    unsigned long long total_cycle = 0; // total cycles for query processing
    unsigned long long io_cycle = 0; // total cycles for query processing
    unsigned long long cpu_cycle = 0; // total cycles for query processing
    unsigned long long cpu_cycle1 = 0; // total cycles for query processing
    unsigned long long cpu_cycle2 = 0; // total cycles for query processing
    unsigned long long cpu_cycle2_1 = 0; // split CPU2 part 1 cycles
    unsigned long long cpu_cycle2_2 = 0; // split CPU2 part 2 cycles
    unsigned long long cpu_cycle3 = 0; // total cycles for query processing
    unsigned long long cpu_cycle4 = 0; // total cycles for query processing
    unsigned long long zero_copy_cpu1_iter_cycle[5] = {0, 0, 0, 0, 0}; // 1st,2nd,3rd,4th,>=5th
    unsigned long long zero_copy_cpu2_iter_cycle[5] = {0, 0, 0, 0, 0}; // 1st,2nd,3rd,4th,>=5th
    unsigned long long zero_copy_cpu3_iter_cycle[5] = {0, 0, 0, 0, 0}; // 1st,2nd,3rd,4th,>=5th
    unsigned long long zero_copy_cpu1_iter_count[5] = {0, 0, 0, 0, 0}; // samples for cpu1
    unsigned long long zero_copy_cpu2_iter_count[5] = {0, 0, 0, 0, 0}; // samples for cpu2
    unsigned long long zero_copy_cpu3_iter_count[5] = {0, 0, 0, 0, 0}; // samples for cpu3
    unsigned n_4k = 0;         // # of 4kB reads
    unsigned n_8k = 0;         // # of 8kB reads
    unsigned n_12k = 0;        // # of 12kB reads
    unsigned n_ios = 0;        // total # of IOs issued
    unsigned read_size = 0;    // total # of bytes read
    unsigned n_cmps_saved = 0; // # cmps saved
    unsigned n_cmps = 0;       // # cmps
    unsigned n_cache_hits = 0; // # cache_hits
    unsigned n_hops = 0;       // # search hops
};

template <typename T>
inline T get_percentile_stats(QueryStats *stats, uint64_t len, float percentile,
                              const std::function<T(const QueryStats &)> &member_fn)
{
    std::vector<T> vals(len);
    for (uint64_t i = 0; i < len; i++)
    {
        vals[i] = member_fn(stats[i]);
    }

    std::sort(vals.begin(), vals.end(), [](const T &left, const T &right) { return left < right; });

    auto retval = vals[(uint64_t)(percentile * len)];
    vals.clear();
    return retval;
}

template <typename T>
inline double get_mean_stats(QueryStats *stats, uint64_t len, const std::function<T(const QueryStats &)> &member_fn)
{
    double avg = 0;
    int zero_count = 0;

    for (uint64_t i = 0; i < len; i++)
    {
        if (member_fn(stats[i]) == 0) {
            zero_count++;
            continue; // Skip this entry if the value is zero
        }
        avg += (double)member_fn(stats[i]);
    }
    if (len - zero_count == 0) {
        return 0; // Avoid division by zero if all entries are zero
    }

    return avg / (len - zero_count); // Divide by the count of non-zero entries
}
} // namespace diskann
