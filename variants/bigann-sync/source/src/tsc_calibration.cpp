// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "tsc_calibration.h"
#include "serialized_tsc.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cpuid.h>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <time.h>
#include <vector>

namespace diskann
{
namespace
{

uint64_t monotonic_raw_ns()
{
    struct timespec now
    {
    };
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &now) != 0)
    {
        throw std::runtime_error("TSC calibration: clock_gettime(CLOCK_MONOTONIC_RAW) failed");
    }
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL + static_cast<uint64_t>(now.tv_nsec);
}

bool invariant_tsc_cpuid()
{
    if (__get_cpuid_max(0x80000000U, nullptr) < 0x80000007U)
    {
        return false;
    }
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    if (__get_cpuid(0x80000007U, &eax, &ebx, &ecx, &edx) == 0)
    {
        return false;
    }
    return (edx & (1U << 8U)) != 0;
}

void sleep_interval(uint64_t interval_ns)
{
    struct timespec request
    {
    };
    request.tv_sec = static_cast<time_t>(interval_ns / 1000000000ULL);
    request.tv_nsec = static_cast<long>(interval_ns % 1000000000ULL);
    while (::nanosleep(&request, &request) != 0)
    {
        if (errno != EINTR)
        {
            throw std::runtime_error("TSC calibration: nanosleep failed");
        }
    }
}

} // namespace

double TscCalibration::cycles_per_microsecond() const
{
    if (!std::isfinite(hz) || hz <= 0.0)
    {
        throw std::logic_error("TSC calibration: invalid frequency");
    }
    return hz / 1000000.0;
}

TscCalibration calibrate_tsc(uint32_t samples, uint64_t interval_ns)
{
    if (samples < 3 || interval_ns < 10000000ULL)
    {
        throw std::invalid_argument("TSC calibration: require at least three samples of at least 10 ms");
    }

    std::vector<double> frequencies;
    frequencies.reserve(samples);
    uint32_t common_aux = 0;
    bool have_aux = false;
    uint32_t attempts = 0;
    const uint32_t max_attempts = samples * 8;
    while (frequencies.size() < samples && attempts++ < max_attempts)
    {
        uint32_t start_aux = 0, end_aux = 0;
        const uint64_t start_ns = monotonic_raw_ns();
        const uint64_t start_tsc = read_serialized_rdtscp(start_aux);

        sleep_interval(interval_ns);

        const uint64_t end_tsc = read_serialized_rdtscp(end_aux);
        const uint64_t end_ns = monotonic_raw_ns();
        if (start_aux != end_aux || end_ns <= start_ns || end_tsc <= start_tsc)
        {
            continue;
        }
        if (!have_aux)
        {
            common_aux = start_aux;
            have_aux = true;
        }
        if (start_aux != common_aux)
        {
            continue;
        }
        const double elapsed_seconds = static_cast<double>(end_ns - start_ns) / 1.0e9;
        const double hz = static_cast<double>(end_tsc - start_tsc) / elapsed_seconds;
        if (!std::isfinite(hz) || hz < 1.0e8 || hz > 1.0e10)
        {
            continue;
        }
        frequencies.push_back(hz);
    }
    if (frequencies.size() != samples)
    {
        throw std::runtime_error(
            "TSC calibration: could not collect same-CPU valid samples; pin the controller thread");
    }

    std::sort(frequencies.begin(), frequencies.end());
    const double median = frequencies[frequencies.size() / 2];
    double max_deviation_ppm = 0.0;
    for (const double hz : frequencies)
    {
        max_deviation_ppm = std::max(max_deviation_ppm, std::abs(hz - median) / median * 1000000.0);
    }
    if (max_deviation_ppm > 20000.0)
    {
        std::ostringstream message;
        message << "TSC calibration: samples differ by " << max_deviation_ppm
                << " ppm (>20000); refusing cycle-to-time conversion";
        throw std::runtime_error(message.str());
    }

    TscCalibration result;
    result.hz = median;
    result.max_deviation_ppm = max_deviation_ppm;
    result.requested_interval_ns = interval_ns;
    result.samples = samples;
    result.rdtscp_aux = common_aux;
    result.invariant_tsc_cpuid = invariant_tsc_cpuid();
    return result;
}

} // namespace diskann
