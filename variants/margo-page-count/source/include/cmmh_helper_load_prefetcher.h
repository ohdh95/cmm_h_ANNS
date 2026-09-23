// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

namespace diskann
{

struct CmmhHelperLoadConfig
{
    bool enabled = false;
    uint32_t workers = 0;
    uint32_t queue_depth = 0;
    uint32_t lookahead = 0;
};

// All fields except the two peak gauges are monotonically increasing between
// reset_metrics() calls. One processed request performs one volatile one-byte
// load from the first byte of a 4 KiB CMM-H page.
struct CmmhHelperLoadMetrics
{
    uint64_t submitted = 0;
    uint64_t enqueued = 0;
    uint64_t deduplicated = 0;
    uint64_t queue_full = 0;
    uint64_t enqueue_failures = 0;
    uint64_t rejected_stopping = 0;
    uint64_t processed = 0;
    uint64_t bytes_touched = 0;
    uint64_t queue_high_watermark = 0;
    uint64_t active_workers_peak = 0;
};

// Validates a complete, explicit helper-load configuration. Disabled mode is
// represented only by false/0/0/0, so a report run cannot silently retain a
// worker, queue, or lookahead setting from another cell.
void validate_cmmh_helper_load_config(const CmmhHelperLoadConfig &config);

class CmmhHelperLoadPrefetcher
{
  public:
    static constexpr size_t PAGE_BYTES = 4096;
    static constexpr size_t LOAD_BYTES = 1;

    explicit CmmhHelperLoadPrefetcher(const CmmhHelperLoadConfig &config);
    ~CmmhHelperLoadPrefetcher();

    CmmhHelperLoadPrefetcher(const CmmhHelperLoadPrefetcher &) = delete;
    CmmhHelperLoadPrefetcher &operator=(const CmmhHelperLoadPrefetcher &) = delete;

    // Non-blocking. The queue is shared by all DiskANN search threads. A page
    // already queued or currently being loaded is deduplicated; a page may be
    // submitted again after the previous load completes because Cylon may
    // evict it later.
    void submit(const void *node_address) noexcept;

    // Wait for both the bounded queue and all worker loads to become idle.
    // Formal measurements call this before taking the batch end timestamp so
    // helper work cannot leak into the next L value or cell.
    void wait_idle();
    void reset_metrics();
    CmmhHelperLoadMetrics metrics() const noexcept;
    void stop();

    const CmmhHelperLoadConfig &config() const noexcept
    {
        return _config;
    }

  private:
    static const volatile uint8_t *page_first_byte(const void *node_address) noexcept;
    void worker_loop(uint32_t worker_id);
    static void update_peak(std::atomic<uint64_t> &peak, uint64_t candidate) noexcept;

    CmmhHelperLoadConfig _config;
    mutable std::mutex _mutex;
    std::condition_variable _work_available;
    std::condition_variable _idle;
    std::deque<const volatile uint8_t *> _queue;
    std::unordered_set<uintptr_t> _queued_or_active;
    std::vector<std::thread> _workers;
    bool _stopping = false;
    uint64_t _active_workers = 0;

    std::atomic<uint64_t> _submitted{0};
    std::atomic<uint64_t> _enqueued{0};
    std::atomic<uint64_t> _deduplicated{0};
    std::atomic<uint64_t> _queue_full{0};
    std::atomic<uint64_t> _enqueue_failures{0};
    std::atomic<uint64_t> _rejected_stopping{0};
    std::atomic<uint64_t> _processed{0};
    std::atomic<uint64_t> _bytes_touched{0};
    std::atomic<uint64_t> _queue_high_watermark{0};
    std::atomic<uint64_t> _active_workers_peak{0};
    std::atomic<uint8_t> _load_sink{0};
};

} // namespace diskann
