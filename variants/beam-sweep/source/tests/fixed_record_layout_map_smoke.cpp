// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "fixed_record_layout_map.h"

#include <array>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace
{

void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void write_u32(std::ofstream &out, uint32_t value)
{
    std::array<char, 4> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<char>((value >> (8U * i)) & 0xffU);
    out.write(bytes.data(), bytes.size());
}

void write_u64(std::ofstream &out, uint64_t value)
{
    std::array<char, 8> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<char>((value >> (8U * i)) & 0xffU);
    out.write(bytes.data(), bytes.size());
}

std::string temp_path()
{
    char pattern[] = "/tmp/diskann-layout-map-XXXXXX";
    const int fd = ::mkstemp(pattern);
    if (fd < 0)
        throw std::runtime_error("mkstemp failed");
    ::close(fd);
    return pattern;
}

void write_fixture(const std::string &path, bool duplicate)
{
    std::vector<uint32_t> order{17, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    if (duplicate)
        order[1] = 17;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    write_u64(out, 16);
    write_u64(out, 2);
    write_u64(out, 18);
    write_u32(out, 16);
    for (size_t i = 0; i < 16; ++i)
        write_u32(out, order[i]);
    write_u32(out, 2);
    write_u32(out, order[16]);
    write_u32(out, order[17]);
    for (uint32_t id = 0; id < 18; ++id)
        write_u32(out, id == 15 || id == 16 ? 1U : 0U);
    if (!out)
        throw std::runtime_error("fixture write failed");
}

} // namespace

int main()
{
    const std::string good = temp_path();
    const std::string bad = temp_path();
    try
    {
        write_fixture(good, false);
        diskann::FixedRecordLayoutMap map;
        map.load(good);
        map.validate_index_geometry(18, 256, 16, 4096);
        require(map.physical_slot(17) == 0, "node 17 slot mismatch");
        require(map.physical_slot(0) == 1, "node 0 slot mismatch");
        require(map.physical_slot(15) == 16, "node 15 slot mismatch");
        require(map.physical_byte_offset(16) == 4096 + 17 * 256, "byte offset mismatch");

        bool geometry_failed = false;
        try
        {
            map.validate_index_geometry(18, 512, 8, 4096);
        }
        catch (const std::invalid_argument &)
        {
            geometry_failed = true;
        }
        require(geometry_failed, "wrong index geometry was accepted");

        write_fixture(bad, true);
        bool duplicate_failed = false;
        try
        {
            diskann::FixedRecordLayoutMap invalid;
            invalid.load(bad);
        }
        catch (const std::invalid_argument &)
        {
            duplicate_failed = true;
        }
        require(duplicate_failed, "duplicate logical ID was accepted");
    }
    catch (...)
    {
        std::remove(good.c_str());
        std::remove(bad.c_str());
        throw;
    }
    std::remove(good.c_str());
    std::remove(bad.c_str());
    return 0;
}
