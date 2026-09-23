// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_timing_policy.h"
#include "monotonic_raw_clock.h"

#include <stdexcept>
#include <string>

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
    require(diskann::parse_cmmh_timing_policy("cpuid-invariant-tsc-v1") ==
                diskann::CmmhTimingPolicy::CpuidInvariantTscV1,
            "strict TSC policy parse mismatch");
    require(diskann::parse_cmmh_timing_policy("clock-monotonic-raw-primary-v1") ==
                diskann::CmmhTimingPolicy::ClockMonotonicRawPrimaryV1,
            "raw-primary policy parse mismatch");
    bool alias_rejected = false;
    try
    {
        (void)diskann::parse_cmmh_timing_policy("monotonic-raw-primary-v1");
    }
    catch (const std::invalid_argument &)
    {
        alias_rejected = true;
    }
    require(alias_rejected, "non-contract timing-policy alias was accepted");

    uint64_t resolution_ns = 0;
    require(diskann::read_monotonic_raw_resolution_ns(resolution_ns) == 0 && resolution_ns > 0,
            "CLOCK_MONOTONIC_RAW resolution failed");
    uint64_t start_ns = 0;
    uint64_t end_ns = 0;
    require(diskann::read_monotonic_raw_ns(start_ns) == 0, "CLOCK_MONOTONIC_RAW start failed");
    do
    {
        require(diskann::read_monotonic_raw_ns(end_ns) == 0, "CLOCK_MONOTONIC_RAW end failed");
    } while (end_ns == start_ns);
    require(end_ns > start_ns, "CLOCK_MONOTONIC_RAW did not advance");
    return 0;
}
