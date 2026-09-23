// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "host_page_cache.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <linux/mempolicy.h>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace diskann
{
namespace
{
constexpr uint64_t INVALID_PAGE = std::numeric_limits<uint64_t>::max();

[[noreturn]] void system_failure(const std::string &operation, int error = errno)
{
    throw std::system_error(error, std::generic_category(), "HostPageCache: " + operation);
}

// A conservative preflight: formal runs must have enough already-free memory
// on their selected node; they must not depend on reclamation or another node.
void check_node_memory(int node, uint64_t bytes)
{
    const std::string path = "/sys/devices/system/node/node" + std::to_string(node) + "/meminfo";
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("HostPageCache: requested NUMA node is unavailable: " + path);

    uint64_t total_kib = 0, free_kib = 0;
    std::string line;
    while (std::getline(file, line))
    {
        std::istringstream fields(line);
        std::string node_word, key, unit;
        int read_node = -1;
        uint64_t value = 0;
        if (fields >> node_word >> read_node >> key >> value >> unit)
        {
            if (read_node == node && unit == "kB" && key == "MemTotal:")
                total_kib = value;
            if (read_node == node && unit == "kB" && key == "MemFree:")
                free_kib = value;
        }
    }
    const uint64_t needed_kib = bytes / 1024;
    if (total_kib < needed_kib || free_kib < needed_kib)
        throw std::runtime_error("HostPageCache: requested NUMA node " + std::to_string(node) +
                                 " lacks enough free memory (need_kib=" + std::to_string(needed_kib) +
                                 ", total_kib=" + std::to_string(total_kib) +
                                 ", free_kib=" + std::to_string(free_kib) + ")");
}

HostPageCache::Placement audit_placement(void *payload, uint64_t pages, int requested_node)
{
    HostPageCache::Placement result;
    result.requested_node = requested_node;
    std::ifstream maps("/proc/self/numa_maps");
    std::string line;
    while (std::getline(maps, line))
    {
        std::istringstream fields(line);
        uintptr_t address = 0;
        if (!(fields >> std::hex >> address) || address != reinterpret_cast<uintptr_t>(payload))
            continue;

        result.evidence = line;
        std::string token;
        uint64_t resident_pages = 0;
        int only_node = -1;
        bool mixed = false;
        while (fields >> token)
        {
            if (token.size() < 4 || token[0] != 'N' || token.find('=') == std::string::npos)
                continue;
            const size_t equal = token.find('=');
            size_t parsed_node = 0, parsed_count = 0;
            const int node = std::stoi(token.substr(1, equal - 1), &parsed_node);
            const uint64_t count = std::stoull(token.substr(equal + 1), &parsed_count);
            if (parsed_node != equal - 1 || parsed_count != token.size() - equal - 1)
                throw std::runtime_error("HostPageCache: malformed NUMA residency token: " + token);
            if (count != 0)
            {
                if (only_node >= 0 && only_node != node)
                    mixed = true;
                only_node = node;
                if (count > pages - std::min(pages, resident_pages))
                    throw std::runtime_error("HostPageCache: NUMA resident page count exceeds cache payload");
                resident_pages += count;
            }
        }
        result.observed_node = mixed ? -1 : only_node;
        result.verified = requested_node >= 0 && !mixed && only_node == requested_node && resident_pages == pages;
        if (requested_node >= 0 && !result.verified)
            throw std::runtime_error("HostPageCache: NUMA placement verification failed: " + line);
        return result;
    }
    result.evidence = "payload VMA unavailable in /proc/self/numa_maps";
    if (requested_node >= 0)
        throw std::runtime_error("HostPageCache: " + result.evidence);
    return result;
}
} // namespace

struct HostPageCache::Impl
{
    Config config;
    Placement placement;
    mutable std::mutex mutex;
    Stats counters;
    uint64_t page_count = 0;
    uint64_t set_count = 0;
    std::unique_ptr<uint64_t[]> tags;
    std::unique_ptr<uint64_t[]> next_slots;
    void *mapping = MAP_FAILED;
    size_t mapping_bytes = 0;
    char *payload = nullptr;

    explicit Impl(const Config &input) : config(input)
    {
        if (config.capacity_bytes == 0 || config.capacity_bytes % PAGE_SIZE != 0)
            throw std::invalid_argument("HostPageCache: capacity must be a nonzero multiple of 4096 bytes");
        if (config.ways == 0 || config.numa_node < -1)
            throw std::invalid_argument("HostPageCache: ways must be positive and NUMA node must be >= -1");
        if (::sysconf(_SC_PAGESIZE) != static_cast<long>(PAGE_SIZE))
            throw std::runtime_error("HostPageCache: this experiment requires 4096-byte OS pages");
        page_count = config.capacity_bytes / PAGE_SIZE;
        if (page_count % config.ways != 0)
            throw std::invalid_argument("HostPageCache: capacity pages must be exactly divisible by ways");
        set_count = page_count / config.ways;
        if (config.capacity_bytes > std::numeric_limits<size_t>::max() - 2 * PAGE_SIZE ||
            page_count > std::numeric_limits<size_t>::max() / sizeof(uint64_t) ||
            set_count > std::numeric_limits<size_t>::max() / sizeof(uint64_t))
            throw std::invalid_argument("HostPageCache: capacity overflows addressable allocation size");

        if (config.numa_node >= 0)
            check_node_memory(config.numa_node, config.capacity_bytes);

        tags.reset(new uint64_t[static_cast<size_t>(page_count)]);
        next_slots.reset(new uint64_t[static_cast<size_t>(set_count)]);
        std::fill_n(tags.get(), page_count, INVALID_PAGE);
        std::fill_n(next_slots.get(), set_count, 0);
        reset_counters();

        // Guard VMAs prevent adjacent anonymous allocations from merging with
        // the payload, so its numa_maps record unambiguously covers this cache.
        mapping_bytes = static_cast<size_t>(config.capacity_bytes + 2 * PAGE_SIZE);
        mapping = ::mmap(nullptr, mapping_bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapping == MAP_FAILED)
            system_failure("mmap cache payload");
        payload = static_cast<char *>(mapping) + PAGE_SIZE;
        try
        {
            if (::mprotect(payload, config.capacity_bytes, PROT_READ | PROT_WRITE) != 0)
                system_failure("mprotect cache payload");
            if (::madvise(payload, config.capacity_bytes, MADV_NOHUGEPAGE) != 0)
                system_failure("MADV_NOHUGEPAGE cache payload");

            if (config.numa_node >= 0)
            {
                constexpr size_t bits_per_word = sizeof(unsigned long) * 8;
                const size_t node = static_cast<size_t>(config.numa_node);
                std::vector<unsigned long> mask(node / bits_per_word + 1, 0);
                mask[node / bits_per_word] |= 1UL << (node % bits_per_word);
                // Linux get_nodes() subtracts one from maxnode before copying
                // its bitmap. Match libnuma's mask-bits-plus-one convention;
                // node+1 would drop our highest (and only) requested node.
                if (::syscall(SYS_mbind, payload, config.capacity_bytes, MPOL_BIND | MPOL_F_STATIC_NODES,
                              mask.data(), mask.size() * bits_per_word + 1, 0UL) != 0)
                    system_failure("mbind requested NUMA node " + std::to_string(config.numa_node));
            }
            // Touch every byte before returning; allocation/faulting is never
            // part of query timing, and every slot is physically backed.
            std::memset(payload, 0, static_cast<size_t>(config.capacity_bytes));
            placement = audit_placement(payload, page_count, config.numa_node);
        }
        catch (...)
        {
            ::munmap(mapping, mapping_bytes);
            mapping = MAP_FAILED;
            throw;
        }
    }

    ~Impl()
    {
        if (mapping != MAP_FAILED)
            ::munmap(mapping, mapping_bytes);
    }

    void reset_counters()
    {
        counters = Stats{};
        counters.cache_bytes = config.capacity_bytes;
        counters.metadata_bytes = (page_count + set_count) * sizeof(uint64_t);
    }

    void fill(int fd, uint64_t offset, char *slot)
    {
        size_t completed = 0;
        while (completed < PAGE_SIZE)
        {
            ++counters.pread_calls;
            const ssize_t count = ::pread(fd, slot + completed, PAGE_SIZE - completed,
                                          static_cast<off_t>(offset + completed));
            if (count < 0)
            {
                const int saved_errno = errno;
                if (saved_errno == EINTR)
                    continue;
                system_failure("pread at byte offset " + std::to_string(offset + completed), saved_errno);
            }
            if (count == 0)
                throw std::runtime_error("HostPageCache: short read/EOF while filling page at byte offset " +
                                         std::to_string(offset));
            completed += static_cast<size_t>(count);
            counters.bytes_read += static_cast<uint64_t>(count);
        }
    }
};

HostPageCache::HostPageCache(const Config &config) : impl_(new Impl(config))
{
}

HostPageCache::~HostPageCache() = default;

void HostPageCache::read(int fd, uint64_t offset, uint64_t len, void *dest)
{
    if (offset % PAGE_SIZE != 0 || len % PAGE_SIZE != 0 || (len != 0 && dest == nullptr) || fd < 0)
        throw std::invalid_argument("HostPageCache: read requires valid fd/destination and 4096-byte offset/length");
    const uint64_t max_offset = static_cast<uint64_t>(std::numeric_limits<off_t>::max());
    if (offset > max_offset || len > max_offset - offset || len > std::numeric_limits<size_t>::max())
        throw std::invalid_argument("HostPageCache: read range overflows addressable offsets/lengths");

    std::lock_guard<std::mutex> lock(impl_->mutex);
    ++impl_->counters.requests;
    char *output = static_cast<char *>(dest);
    for (uint64_t done = 0; done < len; done += PAGE_SIZE)
    {
        const uint64_t page = (offset + done) / PAGE_SIZE;
        // Physical file page (including any index header), not graph node id.
        const uint64_t set = page % impl_->set_count;
        const uint64_t first_slot = set * impl_->config.ways;
        uint64_t chosen = INVALID_PAGE;
        for (uint64_t way = 0; way < impl_->config.ways; ++way)
        {
            if (impl_->tags[first_slot + way] == page)
            {
                chosen = first_slot + way;
                break;
            }
        }
        if (chosen != INVALID_PAGE)
        {
            ++impl_->counters.page_hits;
            // A hit must not advance the FIFO cursor.
        }
        else
        {
            ++impl_->counters.page_misses;
            chosen = first_slot + impl_->next_slots[set];
            if (impl_->tags[chosen] != INVALID_PAGE)
                ++impl_->counters.evictions;
            // Invalidate before overwrite. A failed fill leaves the cursor at
            // this empty slot and can never expose either stale or partial data.
            impl_->tags[chosen] = INVALID_PAGE;
            impl_->fill(fd, offset + done, impl_->payload + chosen * PAGE_SIZE);
            impl_->tags[chosen] = page;
            impl_->next_slots[set] = (impl_->next_slots[set] + 1) % impl_->config.ways;
        }
        std::memcpy(output + done, impl_->payload + chosen * PAGE_SIZE, PAGE_SIZE);
    }
}

void HostPageCache::clear()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::fill_n(impl_->tags.get(), impl_->page_count, INVALID_PAGE);
    std::fill_n(impl_->next_slots.get(), impl_->set_count, 0);
    impl_->reset_counters();
}

void HostPageCache::reset_stats()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->reset_counters();
}

HostPageCache::Stats HostPageCache::stats() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->counters;
}

const HostPageCache::Config &HostPageCache::config() const
{
    return impl_->config;
}

const HostPageCache::Placement &HostPageCache::placement() const
{
    return impl_->placement;
}
} // namespace diskann
