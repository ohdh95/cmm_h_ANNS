// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "fixed_record_layout_map.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace diskann
{
namespace
{

constexpr uint64_t PARTITION_HEADER_BYTES = 3 * sizeof(uint64_t);

uint64_t checked_add(uint64_t left, uint64_t right, const char *label)
{
    if (left > std::numeric_limits<uint64_t>::max() - right)
    {
        throw std::overflow_error(std::string("FixedRecordLayoutMap: ") + label + " overflow");
    }
    return left + right;
}

uint64_t checked_multiply(uint64_t left, uint64_t right, const char *label)
{
    if (left != 0 && right > std::numeric_limits<uint64_t>::max() / left)
    {
        throw std::overflow_error(std::string("FixedRecordLayoutMap: ") + label + " overflow");
    }
    return left * right;
}

void read_exact(std::ifstream &input, char *destination, size_t bytes, const std::string &label)
{
    if (bytes > static_cast<size_t>(std::numeric_limits<std::streamsize>::max()))
    {
        throw std::invalid_argument("FixedRecordLayoutMap: read is too large for streamsize: " + label);
    }
    input.read(destination, static_cast<std::streamsize>(bytes));
    if (static_cast<size_t>(input.gcount()) != bytes)
    {
        throw std::invalid_argument("FixedRecordLayoutMap: short read for " + label);
    }
}

uint32_t read_u32_le(std::ifstream &input, const std::string &label)
{
    std::array<unsigned char, 4> bytes{};
    read_exact(input, reinterpret_cast<char *>(bytes.data()), bytes.size(), label);
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

uint32_t decode_u32_le(const unsigned char *bytes)
{
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

uint64_t read_u64_le(std::ifstream &input, const std::string &label)
{
    std::array<unsigned char, 8> bytes{};
    read_exact(input, reinterpret_cast<char *>(bytes.data()), bytes.size(), label);
    uint64_t value = 0;
    for (uint32_t index = 0; index < bytes.size(); ++index)
    {
        value |= static_cast<uint64_t>(bytes[index]) << (index * 8U);
    }
    return value;
}

uint64_t file_size(std::ifstream &input, const std::string &path)
{
    input.seekg(0, std::ios::end);
    const std::streampos end = input.tellg();
    if (end < 0)
    {
        throw std::invalid_argument("FixedRecordLayoutMap: unable to determine file size: " + path);
    }
    input.seekg(0, std::ios::beg);
    if (!input)
    {
        throw std::invalid_argument("FixedRecordLayoutMap: unable to seek partition file: " + path);
    }
    return static_cast<uint64_t>(end);
}

} // namespace

void FixedRecordLayoutMap::load(const std::string &partition_file)
{
    if (enabled())
    {
        throw std::logic_error("FixedRecordLayoutMap: a mapping is already loaded");
    }

    // The BigANN360M partition is 2.97 GB. Give the stream a large buffer and
    // decode IDs in batches; issuing one C++ stream read per u32 would make map
    // validation dominate experiment setup time.
    std::vector<char> stream_buffer(8U * 1024U * 1024U);
    std::ifstream input;
    input.rdbuf()->pubsetbuf(stream_buffer.data(), static_cast<std::streamsize>(stream_buffer.size()));
    input.open(partition_file, std::ios::in | std::ios::binary);
    if (!input)
    {
        throw std::invalid_argument("FixedRecordLayoutMap: unable to open partition file: " + partition_file);
    }
    const uint64_t actual_file_bytes = file_size(input, partition_file);

    const uint64_t records_per_page = read_u64_le(input, "records_per_page");
    const uint64_t pages = read_u64_le(input, "page_count");
    const uint64_t nodes = read_u64_le(input, "node_count");
    if (records_per_page != 8 && records_per_page != 16)
    {
        std::ostringstream message;
        message << "FixedRecordLayoutMap: records_per_page=" << records_per_page << ", expected 8 or 16";
        throw std::invalid_argument(message.str());
    }
    if (nodes == 0 || nodes > std::numeric_limits<uint32_t>::max())
    {
        throw std::invalid_argument("FixedRecordLayoutMap: node_count must be in [1, UINT32_MAX]");
    }
    const uint64_t expected_pages = checked_add(nodes, records_per_page - 1, "dense page count") / records_per_page;
    if (pages != expected_pages)
    {
        std::ostringstream message;
        message << "FixedRecordLayoutMap: page_count=" << pages << ", expected " << expected_pages;
        throw std::invalid_argument(message.str());
    }

    const uint64_t total_slots = checked_multiply(pages, records_per_page, "physical slot count");
    if (total_slots > std::numeric_limits<uint32_t>::max())
    {
        throw std::invalid_argument("FixedRecordLayoutMap: physical slot count exceeds UINT32_MAX");
    }
    const uint64_t expected_file_bytes =
        checked_add(PARTITION_HEADER_BYTES,
                    checked_add(checked_multiply(pages, sizeof(uint32_t), "page header bytes"),
                                checked_multiply(checked_multiply(nodes, sizeof(uint32_t), "node-list bytes"), 2,
                                                 "node-list plus inverse bytes"),
                                "partition payload bytes"),
                    "partition file bytes");
    if (actual_file_bytes != expected_file_bytes)
    {
        std::ostringstream message;
        message << "FixedRecordLayoutMap: file-size mismatch: expected " << expected_file_bytes << ", got "
                << actual_file_bytes;
        throw std::invalid_argument(message.str());
    }

    const uint32_t invalid = std::numeric_limits<uint32_t>::max();
    std::vector<uint32_t> logical_to_slot(static_cast<size_t>(nodes), invalid);
    uint64_t mapped_nodes = 0;
    for (uint64_t page = 0; page < pages; ++page)
    {
        const uint32_t page_size = read_u32_le(input, "page size");
        if (page_size == 0 || page_size > records_per_page || page_size > nodes - mapped_nodes)
        {
            std::ostringstream message;
            message << "FixedRecordLayoutMap: invalid page " << page << " size " << page_size;
            throw std::invalid_argument(message.str());
        }
        std::array<unsigned char, RECORDS_PER_PAGE * sizeof(uint32_t)> page_ids{};
        read_exact(input, reinterpret_cast<char *>(page_ids.data()), page_size * sizeof(uint32_t), "page node IDs");
        for (uint32_t slot = 0; slot < page_size; ++slot)
        {
            const uint32_t logical_id = decode_u32_le(page_ids.data() + slot * sizeof(uint32_t));
            if (logical_id >= nodes)
            {
                throw std::invalid_argument("FixedRecordLayoutMap: out-of-range logical ID");
            }
            if (logical_to_slot[logical_id] != invalid)
            {
                throw std::invalid_argument("FixedRecordLayoutMap: duplicate logical ID");
            }
            const uint64_t physical_slot =
                checked_add(checked_multiply(page, records_per_page, "physical slot"), slot, "physical slot");
            logical_to_slot[logical_id] = static_cast<uint32_t>(physical_slot);
            ++mapped_nodes;
        }
    }
    if (mapped_nodes != nodes)
    {
        throw std::invalid_argument("FixedRecordLayoutMap: page lists do not contain every logical ID");
    }

    constexpr size_t INVERSE_ENTRIES_PER_BATCH = 1024U * 1024U;
    std::vector<unsigned char> inverse_bytes(INVERSE_ENTRIES_PER_BATCH * sizeof(uint32_t));
    uint64_t logical_id = 0;
    while (logical_id < nodes)
    {
        const size_t entries = static_cast<size_t>(std::min<uint64_t>(INVERSE_ENTRIES_PER_BATCH, nodes - logical_id));
        read_exact(input, reinterpret_cast<char *>(inverse_bytes.data()), entries * sizeof(uint32_t),
                   "logical-id-to-page entries");
        for (size_t index = 0; index < entries; ++index, ++logical_id)
        {
            const uint32_t mapped_page = decode_u32_le(inverse_bytes.data() + index * sizeof(uint32_t));
            const uint32_t expected_page =
                logical_to_slot[static_cast<size_t>(logical_id)] / static_cast<uint32_t>(records_per_page);
            if (mapped_page >= pages || mapped_page != expected_page)
            {
                std::ostringstream message;
                message << "FixedRecordLayoutMap: inverse page mismatch for logical ID " << logical_id;
                throw std::invalid_argument(message.str());
            }
        }
    }
    if (input.peek() != std::char_traits<char>::eof())
    {
        throw std::invalid_argument("FixedRecordLayoutMap: trailing bytes after inverse map");
    }

    records_per_page_ = records_per_page;
    page_count_ = pages;
    logical_to_physical_slot_.swap(logical_to_slot);
}

void FixedRecordLayoutMap::validate_index_geometry(uint64_t node_count, uint64_t record_bytes,
                                                   uint64_t records_per_page, uint64_t page_bytes) const
{
    if (!enabled())
    {
        return;
    }
    if (node_count != logical_to_physical_slot_.size())
    {
        throw std::invalid_argument("FixedRecordLayoutMap: index and mapping node counts differ");
    }
    if ((record_bytes != 256 && record_bytes != 512) || record_bytes * records_per_page != PAGE_BYTES ||
        records_per_page_ != records_per_page ||
        page_bytes != PAGE_BYTES)
    {
        throw std::invalid_argument(
            "FixedRecordLayoutMap: mapping requires 256/512-byte records and 16/8 records per 4096-byte page");
    }
}

bool FixedRecordLayoutMap::enabled() const noexcept
{
    return !logical_to_physical_slot_.empty();
}

uint64_t FixedRecordLayoutMap::physical_slot(uint64_t logical_id) const
{
    if (!enabled() || logical_id >= logical_to_physical_slot_.size())
    {
        throw std::out_of_range("FixedRecordLayoutMap: logical ID is not mapped");
    }
    return logical_to_physical_slot_[static_cast<size_t>(logical_id)];
}

uint64_t FixedRecordLayoutMap::physical_byte_offset(uint64_t logical_id) const
{
    if (!enabled())
        throw std::out_of_range("FixedRecordLayoutMap: logical ID is not mapped");
    return checked_add(PAGE_BYTES, checked_multiply(physical_slot(logical_id), PAGE_BYTES / records_per_page_, "byte offset"),
                       "byte offset");
}

uint64_t FixedRecordLayoutMap::node_count() const noexcept
{
    return logical_to_physical_slot_.size();
}

uint64_t FixedRecordLayoutMap::page_count() const noexcept
{
    return page_count_;
}

uint64_t FixedRecordLayoutMap::records_per_page() const noexcept
{
    return records_per_page_;
}

} // namespace diskann
