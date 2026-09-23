// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace diskann
{

// Exact logical-node to physical-slot map for EXP-20 fixed-record relayouts.
// An empty path means identity placement and therefore does not allocate a map.
class FixedRecordLayoutMap
{
  public:
    // Dedicated DEEP96-float/R31 experiment build; original BIGANN worktree is unchanged.
    static constexpr uint64_t RECORD_BYTES = 512;
    static constexpr uint64_t PAGE_BYTES = 4096;
    static constexpr uint64_t RECORDS_PER_PAGE = PAGE_BYTES / RECORD_BYTES;

    void load(const std::string &partition_file);
    void validate_index_geometry(uint64_t node_count, uint64_t record_bytes, uint64_t records_per_page,
                                 uint64_t page_bytes) const;

    bool enabled() const noexcept;
    uint64_t physical_slot(uint64_t logical_id) const;
    uint64_t physical_byte_offset(uint64_t logical_id) const;
    uint64_t node_count() const noexcept;
    uint64_t page_count() const noexcept;
    uint64_t records_per_page() const noexcept;

  private:
    uint64_t page_count_ = 0;
    uint64_t records_per_page_ = 0;
    std::vector<uint32_t> logical_to_physical_slot_;
};

} // namespace diskann
