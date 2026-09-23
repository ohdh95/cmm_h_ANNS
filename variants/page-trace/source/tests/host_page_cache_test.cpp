// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

// Standalone Linux test; no NVMe, VM, graph index, or benchmark data required.
// Build with g++-11 -std=c++17 -Wall -Wextra -Werror -pthread -Iinclude,
// sources src/host_page_cache.cpp tests/host_page_cache_test.cpp.

#include "host_page_cache.h"

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
std::atomic<bool> inject_pread_eintr{false};
}

// Test-only symbol interposition injects a deterministic EINTR without adding
// production hooks. All other reads use the real Linux pread64 system call.
extern "C" ssize_t pread(int fd, void *buffer, size_t count, off_t offset)
{
    if (inject_pread_eintr.exchange(false))
    {
        errno = EINTR;
        return -1;
    }
    return static_cast<ssize_t>(::syscall(SYS_pread64, fd, buffer, count, offset));
}

namespace
{
using Cache = diskann::HostPageCache;
constexpr size_t PAGE = Cache::PAGE_SIZE;

void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void expect_throw(const std::function<void()> &action, const std::string &message)
{
    bool threw = false;
    try
    {
        action();
    }
    catch (const std::exception &)
    {
        threw = true;
    }
    require(threw, message);
}

unsigned char expected_byte(size_t page, size_t byte)
{
    return static_cast<unsigned char>((page * 31 + byte % 251) % 256);
}

void check_page(const char *buffer, size_t page)
{
    for (size_t byte = 0; byte < PAGE; ++byte)
        require(static_cast<unsigned char>(buffer[byte]) == expected_byte(page, byte),
                "incorrect page bytes for page " + std::to_string(page));
}

class Fixture
{
  public:
    int fd = -1;
    char path[64] = "/tmp/diskann-host-page-cache-test-XXXXXX";

    explicit Fixture(size_t pages, size_t truncate_bytes = 0)
    {
        const int writer = ::mkstemp(path);
        if (writer < 0)
            throw std::runtime_error("mkstemp failed");
        for (size_t page = 0; page < pages; ++page)
        {
            char data[PAGE];
            for (size_t byte = 0; byte < PAGE; ++byte)
                data[byte] = static_cast<char>(expected_byte(page, byte));
            if (::pwrite(writer, data, PAGE, static_cast<off_t>(page * PAGE)) != static_cast<ssize_t>(PAGE))
            {
                ::close(writer);
                ::unlink(path);
                throw std::runtime_error("fixture pwrite failed");
            }
        }
        if ((truncate_bytes != 0 && ::ftruncate(writer, static_cast<off_t>(truncate_bytes)) != 0) ||
            ::fsync(writer) != 0)
        {
            ::close(writer);
            ::unlink(path);
            throw std::runtime_error("fixture preparation failed");
        }
        ::close(writer);
        fd = ::open(path, O_RDONLY | O_DIRECT);
        if (fd < 0)
        {
            ::unlink(path);
            throw std::runtime_error("O_DIRECT fixture open failed: " + std::string(std::strerror(errno)));
        }
        require((::fcntl(fd, F_GETFL) & O_DIRECT) != 0, "fixture must use O_DIRECT");
    }

    ~Fixture()
    {
        if (fd >= 0)
            ::close(fd);
        ::unlink(path);
    }
};

Cache::Config config(size_t pages, size_t ways)
{
    Cache::Config result;
    result.capacity_bytes = pages * PAGE;
    result.ways = ways;
    result.numa_node = -1;
    return result;
}

void test_hit_and_capacity()
{
    Fixture file(4);
    Cache cache(config(4, 2));
    // An intentionally unaligned destination is supported: only cache fill
    // buffers are passed to O_DIRECT, never the caller's scratch address.
    std::vector<char> scratch(PAGE + 1);
    cache.read(file.fd, 0, PAGE, scratch.data() + 1);
    check_page(scratch.data() + 1, 0);
    cache.read(file.fd, 0, PAGE, scratch.data() + 1);
    check_page(scratch.data() + 1, 0);
    const auto stats = cache.stats();
    require(stats.requests == 2 && stats.page_hits == 1 && stats.page_misses == 1,
            "one repeat must produce exactly one hit and one miss");
    require(stats.pread_calls == 1 && stats.bytes_read == PAGE, "hit issued underlying I/O");
    require(stats.cache_bytes == 4 * PAGE && stats.metadata_bytes == (4 + 2) * sizeof(uint64_t),
            "data/metadata capacity accounting mismatch");
    require(cache.config().ways == 2 && cache.placement().requested_node == -1,
            "config/default test placement mismatch");
    require(!cache.placement().verified, "default placement must not claim requested-node verification");
}

void test_fifo_hit_does_not_refresh()
{
    Fixture file(4);
    Cache cache(config(2, 2));
    char scratch[PAGE];
    for (size_t page : {0U, 1U, 0U, 2U, 1U})
    {
        cache.read(file.fd, page * PAGE, PAGE, scratch);
        check_page(scratch, page);
    }
    require(cache.stats().page_hits == 2 && cache.stats().evictions == 1,
            "FIFO must evict old hot page 0, retaining page 1");
    cache.read(file.fd, 0, PAGE, scratch);
    check_page(scratch, 0);
    require(cache.stats().page_misses == 4 && cache.stats().evictions == 2,
            "FIFO old hot victim unexpectedly survived");
}

void test_set_conflicts_and_multi_page()
{
    Fixture file(8);
    Cache cache(config(4, 2)); // Two sets; even pages conflict.
    std::vector<char> scratch(4 * PAGE);
    cache.read(file.fd, 0, 4 * PAGE, scratch.data());
    for (size_t page = 0; page < 4; ++page)
        check_page(scratch.data() + page * PAGE, page);
    require(cache.stats().requests == 1 && cache.stats().page_misses == 4 && cache.stats().pread_calls == 4,
            "multi-page request counters must distinguish requests and pages");
    cache.read(file.fd, 4 * PAGE, PAGE, scratch.data()); // Evicts 0, not 1.
    cache.read(file.fd, PAGE, PAGE, scratch.data());
    check_page(scratch.data(), 1);
    cache.read(file.fd, 2 * PAGE, PAGE, scratch.data());
    check_page(scratch.data(), 2);
    require(cache.stats().page_hits == 2 && cache.stats().evictions == 1,
            "set-local FIFO evicted an unrelated set or wrong insertion");
    cache.read(file.fd, 0, PAGE, scratch.data());
    require(cache.stats().page_misses == 6, "conflicting physical page was not evicted");
}

void test_clear_and_reset_stats()
{
    Fixture file(4);
    Cache cache(config(2, 2));
    char scratch[PAGE];
    cache.read(file.fd, 0, PAGE, scratch);
    cache.read(file.fd, PAGE, PAGE, scratch);
    cache.reset_stats();
    require(cache.stats().requests == 0 && cache.stats().pread_calls == 0 && cache.stats().cache_bytes == 2 * PAGE,
            "reset_stats did not reset counters/preserve allocation sizes");
    cache.read(file.fd, 0, PAGE, scratch);
    require(cache.stats().page_hits == 1 && cache.stats().pread_calls == 0, "reset_stats discarded data");
    cache.read(file.fd, 2 * PAGE, PAGE, scratch);
    cache.read(file.fd, PAGE, PAGE, scratch);
    require(cache.stats().page_hits == 2 && cache.stats().evictions == 1,
            "reset_stats disturbed FIFO insertion order");
    cache.clear();
    require(cache.stats().requests == 0 && cache.stats().evictions == 0, "clear did not reset statistics");
    cache.read(file.fd, PAGE, PAGE, scratch);
    check_page(scratch, 1);
    require(cache.stats().page_misses == 1 && cache.stats().evictions == 0,
            "clear did not invalidate all old entries");
}

void test_failed_fill_never_published()
{
    Fixture file(3, 2 * PAGE + 512);
    Cache cache(config(1, 1));
    char scratch[PAGE];
    cache.read(file.fd, 0, PAGE, scratch);
    expect_throw([&] { cache.read(file.fd, 2 * PAGE, PAGE, scratch); }, "partial final page must fail");
    const auto failed = cache.stats();
    require(failed.page_hits == 0 && failed.page_misses == 2 && failed.evictions == 1,
            "failed fill accounting mismatch");
    require(failed.bytes_read > PAGE && failed.bytes_read < 2 * PAGE, "partial read bytes not accounted");
    expect_throw([&] { cache.read(file.fd, 2 * PAGE, PAGE, scratch); }, "failed page became a cache hit");
    require(cache.stats().page_hits == 0 && cache.stats().page_misses == 3 && cache.stats().evictions == 1,
            "failed fill published data or counted an invalid slot as an eviction");
    cache.read(file.fd, 0, PAGE, scratch);
    check_page(scratch, 0);
    require(cache.stats().page_misses == 4, "damaged old victim was incorrectly retained as valid");
    expect_throw([&] { cache.read(file.fd, 20 * PAGE, PAGE, scratch); }, "EOF read must fail");
    expect_throw([&] { cache.read(file.fd, 20 * PAGE, PAGE, scratch); }, "EOF page became a hit");
}

void test_concurrent_copy_out()
{
    Fixture file(8);
    Cache cache(config(8, 4));
    std::atomic<bool> correct{true};
    std::vector<std::thread> threads;
    constexpr size_t THREADS = 8;
    constexpr size_t READS = 128;
    for (size_t thread = 0; thread < THREADS; ++thread)
    {
        threads.emplace_back([&, thread] {
            try
            {
                char scratch[PAGE];
                for (size_t read = 0; read < READS; ++read)
                {
                    const size_t page = (read + thread) % 8;
                    cache.read(file.fd, page * PAGE, PAGE, scratch);
                    check_page(scratch, page);
                }
            }
            catch (...)
            {
                correct.store(false);
            }
        });
    }
    for (auto &thread : threads)
        thread.join();
    require(correct.load(), "concurrent scratch copies corrupted");
    const auto stats = cache.stats();
    require(stats.requests == THREADS * READS && stats.page_misses == 8 && stats.pread_calls == 8 &&
                stats.page_hits == THREADS * READS - 8,
            "concurrent cache counts imply duplicated fills or lost updates");
}

void test_interrupted_read_retries()
{
    Fixture file(1);
    Cache cache(config(1, 1));
    char scratch[PAGE];
    inject_pread_eintr.store(true);
    cache.read(file.fd, 0, PAGE, scratch);
    check_page(scratch, 0);
    const auto stats = cache.stats();
    require(!inject_pread_eintr.load(), "EINTR injection did not intercept the cache fill");
    require(stats.pread_calls == 2 && stats.page_misses == 1 && stats.bytes_read == PAGE,
            "EINTR retry counters/data mismatch");
    cache.read(file.fd, 0, PAGE, scratch);
    require(cache.stats().pread_calls == 2 && cache.stats().page_hits == 1,
            "successful post-EINTR fill was not published");
}

void test_invalid_arguments_and_numa()
{
    for (const auto &bad : {config(0, 1), config(1, 0), config(3, 2), config(1, 2)})
        expect_throw([&] { Cache cache(bad); }, "invalid capacity/ways accepted");
    auto bad = config(1, 1);
    bad.capacity_bytes += 1;
    expect_throw([&] { Cache cache(bad); }, "unaligned capacity accepted");
    bad = config(1, 1);
    bad.numa_node = -2;
    expect_throw([&] { Cache cache(bad); }, "invalid negative NUMA node accepted");
    bad.numa_node = std::numeric_limits<int>::max();
    expect_throw([&] { Cache cache(bad); }, "missing NUMA node silently fell back");

    Fixture file(1);
    Cache cache(config(1, 1));
    char scratch[PAGE];
    expect_throw([&] { cache.read(file.fd, 1, PAGE, scratch); }, "unaligned offset accepted");
    expect_throw([&] { cache.read(file.fd, 0, 1, scratch); }, "unaligned length accepted");
    expect_throw([&] { cache.read(file.fd, 0, PAGE, nullptr); }, "null destination accepted");
    expect_throw([&] { cache.read(-1, 0, PAGE, scratch); }, "invalid descriptor accepted");
    const uint64_t huge = std::numeric_limits<uint64_t>::max() - PAGE + 1;
    expect_throw([&] { cache.read(file.fd, huge, PAGE, scratch); }, "overflow offset accepted");
    expect_throw([&] { cache.read(file.fd, 0, huge, scratch); }, "overflow length accepted");
    require(cache.stats().requests == 0, "rejected reads changed request counters");
    cache.read(file.fd, 0, 0, nullptr);
    require(cache.stats().requests == 1 && cache.stats().page_misses == 0, "empty request semantics mismatch");
}
} // namespace

int main()
{
    try
    {
        test_hit_and_capacity();
        test_fifo_hit_does_not_refresh();
        test_set_conflicts_and_multi_page();
        test_clear_and_reset_stats();
        test_failed_fill_never_published();
        test_concurrent_copy_out();
        test_interrupted_read_retries();
        test_invalid_arguments_and_numa();
        std::cout << "host_page_cache_test: all 8 tests passed (regular O_DIRECT temporary files)\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << "host_page_cache_test: FAIL: " << error.what() << '\n';
        return 1;
    }
}
