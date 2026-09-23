// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstdint>

namespace diskann
{

struct TscCalibration
{
    double hz = 0.0;
    double max_deviation_ppm = 0.0;
    uint64_t requested_interval_ns = 0;
    uint32_t samples = 0;
    uint32_t rdtscp_aux = 0;
    bool invariant_tsc_cpuid = false;

    double cycles_per_microsecond() const;
};

// Calibrate RDTSCP against CLOCK_MONOTONIC_RAW. Every accepted sample must
// remain on one RDTSCP AUX value. Implausible or inconsistent measurements are
// rejected so callers cannot silently fall back to a nominal CPU frequency.
TscCalibration calibrate_tsc(uint32_t samples = 3, uint64_t interval_ns = 100000000ULL);

} // namespace diskann
