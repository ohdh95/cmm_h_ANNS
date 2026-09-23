// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstdint>
#include <x86intrin.h>

namespace diskann
{

// Fence both sides of RDTSCP so earlier work cannot cross the timestamp and
// later work cannot begin before it. This is used for the measured query's
// outer start/end boundary; raw AUX remains an endpoint observation only.
inline uint64_t read_serialized_rdtscp(uint32_t &aux) noexcept
{
    _mm_lfence();
    const uint64_t cycles = __rdtscp(&aux);
    _mm_lfence();
    return cycles;
}

} // namespace diskann
