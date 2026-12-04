#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr uint64_t page_bytes = 4096;

class ReadOnlyFile {
public:
    explicit ReadOnlyFile(const std::string &path) {
        const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd == -1) throw std::runtime_error(path + ": " + std::strerror(errno));
        struct stat file_stat {};
        if (fstat(fd, &file_stat) == -1 || file_stat.st_size == 0) {
            close(fd);
            throw std::runtime_error("invalid file size: " + path);
        }
        size = file_stat.st_size;
        data = static_cast<const uint8_t *>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        close(fd);
        if (data == MAP_FAILED) throw std::runtime_error("unable to map " + path);
    }

    ~ReadOnlyFile() { munmap(const_cast<uint8_t *>(data), size); }

    ReadOnlyFile(const ReadOnlyFile &) = delete;
    ReadOnlyFile &operator=(const ReadOnlyFile &) = delete;

    const uint8_t *data;
    uint64_t size;
};

template <typename T>
T read(const uint8_t *data) {
    T value;
    std::memcpy(&value, data, sizeof(T));
    return value;
}

void require(bool ok, const std::string &message) {
    if (!ok) throw std::runtime_error(message);
}

void verify_index(const ReadOnlyFile &index, uint64_t nodes, uint64_t dimension, uint64_t record_bytes) {
    require(index.size >= page_bytes, "disk index header missing");
    require(read<uint32_t>(index.data) == 9 && read<uint32_t>(index.data + 4) == 1,
            "unexpected disk index header");
    const uint64_t page_capacity = page_bytes / record_bytes;
    const uint8_t *metadata = index.data + 8;
    require(read<uint64_t>(metadata) == nodes && read<uint64_t>(metadata + 8) == dimension,
            "unexpected vector count or dimension");
    require(read<uint64_t>(metadata + 24) == record_bytes &&
            read<uint64_t>(metadata + 32) == page_capacity, "wrong record geometry");
    require(read<uint64_t>(metadata + 64) == index.size &&
            index.size == (1 + (nodes + page_capacity - 1) / page_capacity) * page_bytes,
            "unexpected disk index size");
}
}

int main(int argc, char **argv) {
    try {
        if (argc != 7) {
            throw std::runtime_error("usage: verify_layout NODE_COUNT IDENTITY_INDEX PARTITION RELAID_INDEX DIMENSION RECORD_BYTES");
        }
        const uint64_t nodes = std::stoull(argv[1]);
        require(nodes > 0 && nodes <= UINT32_MAX, "invalid node count");
        const ReadOnlyFile identity(argv[2]);
        const ReadOnlyFile partition(argv[3]);
        const ReadOnlyFile relaid(argv[4]);
        const uint64_t dimension = std::stoull(argv[5]);
        const uint64_t record_bytes = std::stoull(argv[6]);
        require(record_bytes > 0 && record_bytes <= page_bytes && page_bytes % record_bytes == 0, "invalid record size");
        const uint64_t page_capacity = page_bytes / record_bytes;
        verify_index(identity, nodes, dimension, record_bytes);
        verify_index(relaid, nodes, dimension, record_bytes);
        require(std::memcmp(identity.data, relaid.data, page_bytes) == 0, "disk headers differ");

        const uint64_t pages = (nodes + page_capacity - 1) / page_capacity;
        const uint64_t expected_map_bytes = 24 + (pages + 2 * nodes) * sizeof(uint32_t);
        require(partition.size == expected_map_bytes, "unexpected mapping file size");
        require(read<uint64_t>(partition.data) == page_capacity &&
                read<uint64_t>(partition.data + 8) == pages &&
                read<uint64_t>(partition.data + 16) == nodes, "wrong mapping header");
        const uint8_t *members = partition.data + 24;
        const uint8_t *reverse = members + (pages + nodes) * sizeof(uint32_t);
        const uint8_t *cursor = members;
        uint64_t pages_changed = 0;
        std::vector<bool> seen(nodes, false);
        madvise(const_cast<uint8_t *>(identity.data), identity.size, MADV_WILLNEED);
        for (uint64_t page = 0; page < pages; ++page) {
            require(cursor + sizeof(uint32_t) <= reverse, "truncated mapping");
            const uint32_t count = read<uint32_t>(cursor);
            cursor += sizeof(uint32_t);
            if (count == 0 || count > page_capacity || cursor + count * sizeof(uint32_t) > reverse) {
                throw std::runtime_error("invalid member count at page " + std::to_string(page));
            }
            bool changed = false;
            for (uint32_t slot = 0; slot < count; ++slot) {
                const uint32_t node = read<uint32_t>(cursor);
                cursor += sizeof(uint32_t);
                if (node >= nodes || seen[node] || read<uint32_t>(reverse + node * uint64_t{4}) != page) {
                    throw std::runtime_error("invalid mapping at node " + std::to_string(node));
                }
                seen[node] = true;
                changed |= node / page_capacity != page;
                const auto *before = identity.data + page_bytes + node * record_bytes;
                const auto *after = relaid.data + (page + 1) * page_bytes + slot * record_bytes;
                if (std::memcmp(before, after, record_bytes) != 0) {
                    throw std::runtime_error("record bytes differ at node " + std::to_string(node));
                }
            }
            pages_changed += changed;
        }
        require(cursor == reverse, "wrong mapping member total");
        require(pages_changed > 0, "input layouts use identical page assignments");
        std::cout << argv[4] << " verified "
                  << nodes << " byte-identical records, " << pages << " pages, "
                  << pages_changed << " pages with changed membership\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
