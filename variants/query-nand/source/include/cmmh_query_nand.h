#pragma once

// EXP43: single-consumer, T1-only diagnostic MMIO snapshots. No reset or
// data-page access occurs here. These VM exits are not free: measure ON/OFF.
#include <cstdint>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "monotonic_raw_clock.h"

namespace diskann
{
struct QueryNandSnapshot
{
    uint64_t demand = 0, generation = 0, begin_ns = 0, end_ns = 0;
    int clock_error = 0;
};
struct QueryNandSample { QueryNandSnapshot before, after; };

inline uint64_t query_nand_delta(const QueryNandSnapshot &a, const QueryNandSnapshot &b)
{
    if (a.clock_error || b.clock_error || a.end_ns < a.begin_ns || b.begin_ns < a.end_ns ||
        b.end_ns < b.begin_ns || a.generation != b.generation ||
        a.generation == UINT64_MAX || a.demand == UINT64_MAX || b.demand == UINT64_MAX || b.demand < a.demand)
        throw std::runtime_error("invalid query NAND counter/timestamp boundary");
    return b.demand - a.demand;
}

class CmmhQueryNand
{
    void *mapping_ = MAP_FAILED;
    uint64_t read(size_t offset) const noexcept
    {
#if defined(__x86_64__)
        uint64_t value;
        const auto address = static_cast<const char *>(mapping_) + 0xe00 + offset;
        asm volatile("lfence\n\tmovq (%1), %0\n\tlfence" : "=r"(value) : "r"(address) : "memory");
        return value;
#else
#error EXP43 MMIO telemetry currently requires x86_64
#endif
    }
public:
    explicit CmmhQueryNand(const std::string &resource)
    {
        const auto slash = resource.find_last_of('/');
        if (slash == std::string::npos || resource.substr(slash + 1) != "resource0" ||
            resource.rfind("/sys/bus/pci/devices/", 0) != 0 || resource.find("..") != std::string::npos)
            throw std::runtime_error("query NAND requires explicit PCI sysfs resource0");
        const auto parent = resource.substr(0, slash + 1);
        auto attribute = [&](const char *name) {
            std::ifstream file(parent + name); std::string value; file >> value; return value;
        };
        if (attribute("vendor") != "0x1d1d" || attribute("device") != "0x1f1f" ||
            attribute("class") != "0x010802")
            throw std::runtime_error("query NAND requires the expected FEMU NVMe PCI function");
        int fd = ::open(resource.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) throw std::runtime_error("cannot open query NAND resource0");
        mapping_ = ::mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
        ::close(fd);
        if (mapping_ == MAP_FAILED) throw std::runtime_error("cannot map query NAND resource0");
        if (read(0) != UINT64_C(0x315952514e4c5943) || read(8) != ((UINT64_C(4096) << 32) | 1))
        {
            ::munmap(mapping_, 4096); mapping_ = MAP_FAILED;
            throw std::runtime_error("query NAND MMIO magic/ABI mismatch; require EXP43-enabled Cylon");
        }
    }
    ~CmmhQueryNand() { if (mapping_ != MAP_FAILED) ::munmap(mapping_, 4096); }
    CmmhQueryNand(const CmmhQueryNand &) = delete;
    CmmhQueryNand &operator=(const CmmhQueryNand &) = delete;
    QueryNandSnapshot snapshot() const noexcept
    {
        QueryNandSnapshot s;
        s.clock_error = read_monotonic_raw_ns(s.begin_ns);
        s.demand = read(0x10); // atomically latches all counts and generation
        s.generation = read(0x18);
        s.clock_error |= read_monotonic_raw_ns(s.end_ns);
        return s;
    }
};

inline std::string query_nand_path(const std::string &prefix, uint32_t l)
{ return prefix + "_" + std::to_string(l) + "_query_nand.csv"; }

inline void write_query_nand_csv(const std::string &path, uint32_t l,
                                  const std::vector<QueryNandSample> &rows,
                                  const std::vector<uint32_t> &ids)
{
    if (rows.empty() || rows.size() != ids.size()) throw std::runtime_error("query NAND row count mismatch");
    std::ostringstream out;
    out << "schema,search_l,row_index,original_query_id,nand_demand_reads,nand_generation,nand_before,nand_after,"
           "between_query_nand_reads,before_begin_ns,before_end_ns,after_begin_ns,after_end_ns\n";
    for (size_t i = 0; i < rows.size(); ++i)
    {
        const auto &s = rows[i];
        const auto delta = query_nand_delta(s.before, s.after);
        const auto gap = i ? query_nand_delta(rows[i - 1].after, s.before) : 0;
        out << "cmmh-query-nand/v1," << l << ',' << i << ',' << ids[i] << ',' << delta << ','
            << s.before.generation << ',' << s.before.demand << ',' << s.after.demand << ',' << gap << ','
            << s.before.begin_ns << ',' << s.before.end_ns << ',' << s.after.begin_ns << ',' << s.after.end_ns << '\n';
    }
    const std::string payload = out.str();
    std::string temp = path + ".tmp.XXXXXX";
    int fd = ::mkstemp(&temp[0]);
    if (fd < 0) throw std::runtime_error("cannot create query NAND CSV temporary file");
    try
    {
        size_t offset = 0;
        while (offset < payload.size())
        {
            const auto n = ::write(fd, payload.data() + offset, payload.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("query NAND CSV write failed");
            offset += static_cast<size_t>(n);
        }
        if (::fsync(fd) || ::link(temp.c_str(), path.c_str()))
            throw std::runtime_error("query NAND CSV sync/no-replace publication failed");
        ::close(fd); ::unlink(temp.c_str());
    }
    catch (...) { ::close(fd); ::unlink(temp.c_str()); throw; }
}
}
