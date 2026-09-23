// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <stdexcept>
#include <string>

namespace diskann
{

enum class CmmhTimingPolicy
{
    CpuidInvariantTscV1,
    ClockMonotonicRawPrimaryV1
};

inline constexpr const char *CPUID_INVARIANT_TSC_V1 = "cpuid-invariant-tsc-v1";
inline constexpr const char *CLOCK_MONOTONIC_RAW_PRIMARY_V1 = "clock-monotonic-raw-primary-v1";

inline CmmhTimingPolicy parse_cmmh_timing_policy(const std::string &value)
{
    if (value == CPUID_INVARIANT_TSC_V1)
        return CmmhTimingPolicy::CpuidInvariantTscV1;
    if (value == CLOCK_MONOTONIC_RAW_PRIMARY_V1)
        return CmmhTimingPolicy::ClockMonotonicRawPrimaryV1;
    throw std::invalid_argument("--cmmh_timing_policy must be exactly " + std::string(CPUID_INVARIANT_TSC_V1) +
                                " or " + CLOCK_MONOTONIC_RAW_PRIMARY_V1);
}

inline const char *cmmh_timing_policy_name(CmmhTimingPolicy policy) noexcept
{
    return policy == CmmhTimingPolicy::ClockMonotonicRawPrimaryV1 ? CLOCK_MONOTONIC_RAW_PRIMARY_V1
                                                                  : CPUID_INVARIANT_TSC_V1;
}

inline bool monotonic_raw_is_primary(CmmhTimingPolicy policy) noexcept
{
    return policy == CmmhTimingPolicy::ClockMonotonicRawPrimaryV1;
}

} // namespace diskann
