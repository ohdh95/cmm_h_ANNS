#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

constexpr uint64_t PAGE_BYTES = 4096;
constexpr uint64_t RECORD_BYTES = 256;
constexpr uint64_t RECORDS_PER_PAGE = PAGE_BYTES / RECORD_BYTES;

uint32_t read_u32_le(const unsigned char *bytes)
{
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8U) |
           (static_cast<uint32_t>(bytes[2]) << 16U) | (static_cast<uint32_t>(bytes[3]) << 24U);
}

uint64_t read_u64_le(const unsigned char *bytes)
{
    uint64_t value = 0;
    for (uint32_t index = 0; index < 8; ++index)
        value |= static_cast<uint64_t>(bytes[index]) << (index * 8U);
    return value;
}

void write_u32_le(std::ofstream &output, uint32_t value)
{
    std::array<unsigned char, 4> bytes{};
    for (uint32_t index = 0; index < bytes.size(); ++index)
        bytes[index] = static_cast<unsigned char>((value >> (index * 8U)) & 0xffU);
    output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void write_u64_le(std::ofstream &output, uint64_t value)
{
    std::array<unsigned char, 8> bytes{};
    for (uint32_t index = 0; index < bytes.size(); ++index)
        bytes[index] = static_cast<unsigned char>((value >> (index * 8U)) & 0xffU);
    output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<unsigned char> read_file(const std::string &path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        throw std::runtime_error("unable to open input: " + path);
    const std::streampos end = input.tellg();
    if (end < 0 || static_cast<uint64_t>(end) > std::numeric_limits<size_t>::max())
        throw std::runtime_error("invalid input size: " + path);
    std::vector<unsigned char> bytes(static_cast<size_t>(end));
    input.seekg(0, std::ios::beg);
    input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (static_cast<size_t>(input.gcount()) != bytes.size())
        throw std::runtime_error("short input read: " + path);
    return bytes;
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        if (argc != 4)
            throw std::invalid_argument("usage: make_fixed_record_relayout IDENTITY RELAID MAP");

        const std::vector<unsigned char> identity = read_file(argv[1]);
        if (identity.size() < PAGE_BYTES)
            throw std::invalid_argument("identity index is smaller than its metadata page");
        const uint32_t metadata_rows = read_u32_le(identity.data());
        const uint32_t metadata_columns = read_u32_le(identity.data() + 4);
        const uint64_t node_count = read_u64_le(identity.data() + 8);
        const uint64_t max_node_len = read_u64_le(identity.data() + 32);
        const uint64_t nodes_per_sector = read_u64_le(identity.data() + 40);
        if (metadata_rows == 0 || metadata_columns != 1 || node_count == 0 ||
            node_count > std::numeric_limits<uint32_t>::max())
            throw std::invalid_argument("invalid disk-index metadata");
        if (max_node_len != RECORD_BYTES || nodes_per_sector != RECORDS_PER_PAGE)
            throw std::invalid_argument("test requires 256-byte records and 16 records per page");

        const uint64_t page_count = (node_count + RECORDS_PER_PAGE - 1) / RECORDS_PER_PAGE;
        const uint64_t expected_bytes = PAGE_BYTES + page_count * PAGE_BYTES;
        if (identity.size() != expected_bytes)
            throw std::invalid_argument("identity index size does not match fixed-record geometry");

        std::vector<uint32_t> physical_to_logical(static_cast<size_t>(node_count));
        std::vector<uint32_t> logical_to_slot(static_cast<size_t>(node_count));
        for (uint64_t slot = 0; slot < node_count; ++slot)
        {
            const uint32_t logical_id = static_cast<uint32_t>(node_count - 1 - slot);
            physical_to_logical[static_cast<size_t>(slot)] = logical_id;
            logical_to_slot[logical_id] = static_cast<uint32_t>(slot);
        }

        std::vector<unsigned char> relaid(identity.size(), 0);
        std::copy(identity.begin(), identity.begin() + PAGE_BYTES, relaid.begin());
        for (uint64_t slot = 0; slot < node_count; ++slot)
        {
            const uint64_t logical_id = physical_to_logical[static_cast<size_t>(slot)];
            const uint64_t source = PAGE_BYTES + logical_id * RECORD_BYTES;
            const uint64_t destination = PAGE_BYTES + slot * RECORD_BYTES;
            std::copy(identity.begin() + static_cast<size_t>(source),
                      identity.begin() + static_cast<size_t>(source + RECORD_BYTES),
                      relaid.begin() + static_cast<size_t>(destination));
        }

        std::ofstream relaid_output(argv[2], std::ios::binary | std::ios::trunc);
        relaid_output.write(reinterpret_cast<const char *>(relaid.data()),
                            static_cast<std::streamsize>(relaid.size()));
        if (!relaid_output)
            throw std::runtime_error("failed to write relaid index");

        std::ofstream map_output(argv[3], std::ios::binary | std::ios::trunc);
        write_u64_le(map_output, RECORDS_PER_PAGE);
        write_u64_le(map_output, page_count);
        write_u64_le(map_output, node_count);
        for (uint64_t page = 0; page < page_count; ++page)
        {
            const uint64_t begin = page * RECORDS_PER_PAGE;
            const uint32_t page_size = static_cast<uint32_t>(std::min<uint64_t>(RECORDS_PER_PAGE, node_count - begin));
            write_u32_le(map_output, page_size);
            for (uint32_t offset = 0; offset < page_size; ++offset)
                write_u32_le(map_output, physical_to_logical[static_cast<size_t>(begin + offset)]);
        }
        for (uint64_t logical_id = 0; logical_id < node_count; ++logical_id)
            write_u32_le(map_output, logical_to_slot[static_cast<size_t>(logical_id)] / RECORDS_PER_PAGE);
        if (!map_output)
            throw std::runtime_error("failed to write layout map");

        std::cout << "Fixed-record relayout fixture: nodes=" << node_count << " pages=" << page_count << std::endl;
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
