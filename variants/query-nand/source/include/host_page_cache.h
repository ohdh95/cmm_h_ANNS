// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace diskann
{
// EXP-34: persistent, file-page-addressed host DRAM cache. One instance must
// serve exactly one immutable opened file; the reader invalidates it on close
// or file change. This class does not own or close the supplied descriptor.
// A single mutex protects lookup, blocking fill, and copy-out. This is safe for
// concurrent callers, but serializes T8 fills; T1 is the primary experiment.
class HostPageCache
{
  public:
    static constexpr uint64_t PAGE_SIZE = 4096;

    struct Config
    {
        uint64_t capacity_bytes = 0;
        size_t ways = 16;
        // -1 explicitly permits default placement for portable tests only.
        int numa_node = 1;
    };

    struct Stats
    {
        // requests counts validated read() calls, including zero-length calls.
        // Hits/misses count pages, including a miss whose fill fails.
        uint64_t requests = 0;
        uint64_t page_hits = 0;
        uint64_t page_misses = 0;
        // Evictions count valid victims invalidated, even if their fill fails.
        uint64_t evictions = 0;
        // Every underlying pread attempt counts, including EINTR/errors.
        uint64_t pread_calls = 0;
        // Actual positive pread return bytes, including unsuccessful fills.
        uint64_t bytes_read = 0;
        uint64_t cache_bytes = 0;
        // Exact tag/FIFO table allocation sizes; excludes allocator, object,
        // kernel, and two nonresident guard pages' virtual-address overhead.
        uint64_t metadata_bytes = 0;
    };

    struct Placement
    {
        int requested_node = -1;
        int observed_node = -1; // -1 if unavailable or more than one node.
        bool verified = false;
        // Initial, fully prefaulted payload's /proc/self/numa_maps record.
        std::string evidence;
    };

    // Allocates the entire exact-size payload, binds before first touch, and
    // prefaults before returning. Requested NUMA placement failures throw.
    explicit HostPageCache(const Config &config);
    ~HostPageCache();
    HostPageCache(const HostPageCache &) = delete;
    HostPageCache &operator=(const HostPageCache &) = delete;

    // Offset and len must be multiples of 4096. dest need not be aligned.
    // Splits a multi-page request; fills directly into aligned cache slots,
    // then copies to caller-owned scratch while locked. A failed fill is never
    // published. On a multi-page error, earlier destination pages may already
    // have been copied. Throws invalid_argument/system_error/runtime_error.
    void read(int fd, uint64_t offset, uint64_t len, void *dest);

    // clear invalidates all entries and resets counters without zeroing data.
    void clear();
    // reset_stats preserves cache contents and the FIFO insertion order.
    void reset_stats();
    Stats stats() const;
    const Config &config() const;
    const Placement &placement() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace diskann
