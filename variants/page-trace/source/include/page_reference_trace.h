// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.
#pragma once

#include <cerrno>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace diskann
{
// Logical node-consumption trace, NOT a CPU-load/CXL-transaction trace.
// T1 only. No allocation or file I/O in record(); overflow invalidates the pass.
class PageReferenceTrace
{
  public:
    struct Record { uint32_t query; uint32_t node; uint64_t file_page; };
    static_assert(sizeof(Record) == 16, "trace record ABI");
    explicit PageReferenceTrace(uint64_t capacity) : records_(checked_capacity(capacity)) {}

    void reset(uint64_t queries)
    {
        if (!queries || queries > std::numeric_limits<uint32_t>::max())
            throw std::invalid_argument("page trace query count out of range");
        query_count_ = queries;
        count_ = 0;
        begun_ = 0;
        failed_ = false;
    }
    void begin_query(uint64_t query) noexcept
    {
        if (query != begun_ || query >= query_count_) failed_ = true;
        query_ = static_cast<uint32_t>(query);
        ++begun_;
    }
    void record(uint32_t node, uint64_t file_offset, uint64_t bytes) noexcept
    {
        // This experiment intentionally supports one-page fixed records only.
        // Do not invent the access order of multi-page node implementations.
        if (!bytes || bytes > 4096 || file_offset % 4096 + bytes > 4096 ||
            !begun_ || begun_ > query_count_ || count_ >= records_.size())
        {
            failed_ = true;
            return;
        }
        records_[count_++] = {query_, node, file_offset / 4096};
    }
    uint64_t size() const noexcept { return count_; }
    void validate() const
    {
        if (failed_ || !count_ || begun_ != query_count_)
            throw std::runtime_error("invalid/incomplete page trace: overflow, query order, or multi-page record");
    }
    static std::string path(const std::string &prefix, uint32_t l)
    { return prefix + "_" + std::to_string(l) + "_page_trace.bin"; }
    static void require_absent(const std::string &path)
    {
        struct stat st;
        if (::lstat(path.c_str(), &st) == 0 || errno != ENOENT)
            throw std::runtime_error("page trace output already exists or cannot be inspected: " + path);
    }
    void save(const std::string &path) const
    {
        validate();
        const uint32_t endian = 1;
        if (*reinterpret_cast<const unsigned char *>(&endian) != 1)
            throw std::runtime_error("page trace serialization requires little endian");
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) throw std::runtime_error("cannot create exclusive page trace: " + path);
        try
        {
            const char magic[8] = {'D','P','G','T','R','C','1',0};
            const uint64_t header[6] = {1, 56, 16, 4096, query_count_, count_};
            write_all(fd, magic, sizeof(magic));
            write_all(fd, header, sizeof(header));
            write_all(fd, records_.data(), count_ * sizeof(Record));
            if (::fsync(fd)) throw std::runtime_error("page trace fsync failed");
        }
        catch (...) { ::close(fd); throw; } // retain any partial artifact for diagnosis
        if (::close(fd)) throw std::runtime_error("page trace close failed");
    }
  private:
    static size_t checked_capacity(uint64_t n)
    {
        if (!n || n > std::numeric_limits<size_t>::max() / sizeof(Record))
            throw std::invalid_argument("page trace capacity out of range");
        return static_cast<size_t>(n);
    }
    static void write_all(int fd, const void *data, size_t bytes)
    {
        const auto *p = static_cast<const char *>(data);
        while (bytes)
        {
            const ssize_t n = ::write(fd, p, bytes);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("page trace short write");
            p += n; bytes -= static_cast<size_t>(n);
        }
    }
    std::vector<Record> records_;
    uint64_t count_ = 0, query_count_ = 0, begun_ = 0;
    uint32_t query_ = 0;
    bool failed_ = false;
};
} // namespace diskann
