// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cerrno>
#include <cstdint>

#ifndef _WINDOWS
#include <time.h>
#endif

namespace diskann
{

// This non-throwing form is safe to call inside an OpenMP region. Callers must
// record and validate the returned error after the parallel region completes.
inline int read_monotonic_raw_ns(uint64_t &result_ns) noexcept
{
#ifndef _WINDOWS
    struct timespec now
    {
    };
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &now) != 0)
        return errno == 0 ? EIO : errno;
    if (now.tv_sec < 0 || now.tv_nsec < 0 || now.tv_nsec >= 1000000000L)
        return ERANGE;
    result_ns = static_cast<uint64_t>(now.tv_sec) * 1000000000ULL + static_cast<uint64_t>(now.tv_nsec);
    return 0;
#else
    (void)result_ns;
    return EINVAL;
#endif
}

inline int read_monotonic_raw_resolution_ns(uint64_t &result_ns) noexcept
{
#ifndef _WINDOWS
    struct timespec resolution
    {
    };
    if (::clock_getres(CLOCK_MONOTONIC_RAW, &resolution) != 0)
        return errno == 0 ? EIO : errno;
    if (resolution.tv_sec < 0 || resolution.tv_nsec < 0 || resolution.tv_nsec >= 1000000000L)
        return ERANGE;
    result_ns = static_cast<uint64_t>(resolution.tv_sec) * 1000000000ULL +
                static_cast<uint64_t>(resolution.tv_nsec);
    return result_ns == 0 ? ERANGE : 0;
#else
    (void)result_ns;
    return EINVAL;
#endif
}

} // namespace diskann
