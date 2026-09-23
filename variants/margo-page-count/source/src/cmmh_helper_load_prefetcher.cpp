// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_helper_load_prefetcher.h"

#include <cstdio>
#include <stdexcept>

#ifdef __linux__
#include <sys/prctl.h>
#endif

namespace diskann
{

void validate_cmmh_helper_load_config(const CmmhHelperLoadConfig &config)
{
    if (!config.enabled)
    {
        if (config.workers != 0 || config.queue_depth != 0 || config.lookahead != 0)
        {
            throw std::invalid_argument(
                "disabled CMM-H helper-load requires workers=0, queue_depth=0, and lookahead=0");
        }
        return;
    }

    if (config.workers == 0)
        throw std::invalid_argument("enabled CMM-H helper-load requires workers > 0");
    if (config.queue_depth == 0)
        throw std::invalid_argument("enabled CMM-H helper-load requires queue_depth > 0");
    if (config.lookahead == 0)
        throw std::invalid_argument("enabled CMM-H helper-load requires lookahead > 0");
    if (config.workers > 256)
        throw std::invalid_argument("CMM-H helper-load workers must be <= 256");
    if (config.queue_depth > 1048576)
        throw std::invalid_argument("CMM-H helper-load queue_depth must be <= 1048576");
    if (config.lookahead > config.queue_depth)
        throw std::invalid_argument("CMM-H helper-load lookahead must be <= queue_depth");
}

CmmhHelperLoadPrefetcher::CmmhHelperLoadPrefetcher(const CmmhHelperLoadConfig &config) : _config(config)
{
    validate_cmmh_helper_load_config(_config);
    if (!_config.enabled)
        return;

    _queued_or_active.reserve(static_cast<size_t>(_config.queue_depth) + static_cast<size_t>(_config.workers));
    _workers.reserve(_config.workers);
    try
    {
        for (uint32_t worker = 0; worker < _config.workers; ++worker)
            _workers.emplace_back(&CmmhHelperLoadPrefetcher::worker_loop, this, worker);
    }
    catch (...)
    {
        {
            std::lock_guard<std::mutex> guard(_mutex);
            _stopping = true;
        }
        _work_available.notify_all();
        for (auto &worker : _workers)
        {
            if (worker.joinable())
                worker.join();
        }
        throw;
    }
}

CmmhHelperLoadPrefetcher::~CmmhHelperLoadPrefetcher()
{
    stop();
}

const volatile uint8_t *CmmhHelperLoadPrefetcher::page_first_byte(const void *node_address) noexcept
{
    const uintptr_t address = reinterpret_cast<uintptr_t>(node_address);
    return reinterpret_cast<const volatile uint8_t *>(address & ~(static_cast<uintptr_t>(PAGE_BYTES) - 1U));
}

void CmmhHelperLoadPrefetcher::update_peak(std::atomic<uint64_t> &peak, uint64_t candidate) noexcept
{
    uint64_t observed = peak.load(std::memory_order_relaxed);
    while (observed < candidate &&
           !peak.compare_exchange_weak(observed, candidate, std::memory_order_relaxed, std::memory_order_relaxed))
    {
    }
}

void CmmhHelperLoadPrefetcher::submit(const void *node_address) noexcept
{
    _submitted.fetch_add(1, std::memory_order_relaxed);
    if (!_config.enabled || node_address == nullptr)
    {
        _rejected_stopping.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    const volatile uint8_t *page = page_first_byte(node_address);
    const uintptr_t page_key = reinterpret_cast<uintptr_t>(page);
    {
        std::lock_guard<std::mutex> guard(_mutex);
        if (_stopping)
        {
            _rejected_stopping.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (_queued_or_active.find(page_key) != _queued_or_active.end())
        {
            _deduplicated.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (_queue.size() >= _config.queue_depth)
        {
            _queue_full.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        bool inserted = false;
        try
        {
            inserted = _queued_or_active.insert(page_key).second;
            if (!inserted)
            {
                _deduplicated.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            _queue.push_back(page);
        }
        catch (...)
        {
            if (inserted)
                _queued_or_active.erase(page_key);
            _enqueue_failures.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        _enqueued.fetch_add(1, std::memory_order_relaxed);
        update_peak(_queue_high_watermark, _queue.size());
    }
    _work_available.notify_one();
}

void CmmhHelperLoadPrefetcher::worker_loop(uint32_t worker_id)
{
#ifdef __linux__
    char thread_name[16]{};
    std::snprintf(thread_name, sizeof(thread_name), "cmmh-hlp-%u", worker_id);
    (void)::prctl(PR_SET_NAME, thread_name, 0, 0, 0);
#else
    (void)worker_id;
#endif
    for (;;)
    {
        const volatile uint8_t *page = nullptr;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _work_available.wait(lock, [this] { return _stopping || !_queue.empty(); });
            if (_queue.empty())
            {
                if (_stopping)
                    return;
                continue;
            }
            page = _queue.front();
            _queue.pop_front();
            ++_active_workers;
            update_peak(_active_workers_peak, _active_workers);
        }

        const uint8_t value = *page;
        _load_sink.fetch_xor(value, std::memory_order_relaxed);
        _processed.fetch_add(1, std::memory_order_relaxed);
        _bytes_touched.fetch_add(LOAD_BYTES, std::memory_order_relaxed);

        {
            std::lock_guard<std::mutex> guard(_mutex);
            _queued_or_active.erase(reinterpret_cast<uintptr_t>(page));
            --_active_workers;
            if (_queue.empty() && _active_workers == 0)
                _idle.notify_all();
        }
    }
}

void CmmhHelperLoadPrefetcher::wait_idle()
{
    if (!_config.enabled)
        return;
    std::unique_lock<std::mutex> lock(_mutex);
    _idle.wait(lock, [this] { return _queue.empty() && _active_workers == 0; });
}

void CmmhHelperLoadPrefetcher::reset_metrics()
{
    wait_idle();
    _submitted.store(0, std::memory_order_relaxed);
    _enqueued.store(0, std::memory_order_relaxed);
    _deduplicated.store(0, std::memory_order_relaxed);
    _queue_full.store(0, std::memory_order_relaxed);
    _enqueue_failures.store(0, std::memory_order_relaxed);
    _rejected_stopping.store(0, std::memory_order_relaxed);
    _processed.store(0, std::memory_order_relaxed);
    _bytes_touched.store(0, std::memory_order_relaxed);
    _queue_high_watermark.store(0, std::memory_order_relaxed);
    _active_workers_peak.store(0, std::memory_order_relaxed);
    _load_sink.store(0, std::memory_order_relaxed);
}

CmmhHelperLoadMetrics CmmhHelperLoadPrefetcher::metrics() const noexcept
{
    CmmhHelperLoadMetrics result;
    result.submitted = _submitted.load(std::memory_order_relaxed);
    result.enqueued = _enqueued.load(std::memory_order_relaxed);
    result.deduplicated = _deduplicated.load(std::memory_order_relaxed);
    result.queue_full = _queue_full.load(std::memory_order_relaxed);
    result.enqueue_failures = _enqueue_failures.load(std::memory_order_relaxed);
    result.rejected_stopping = _rejected_stopping.load(std::memory_order_relaxed);
    result.processed = _processed.load(std::memory_order_relaxed);
    result.bytes_touched = _bytes_touched.load(std::memory_order_relaxed);
    result.queue_high_watermark = _queue_high_watermark.load(std::memory_order_relaxed);
    result.active_workers_peak = _active_workers_peak.load(std::memory_order_relaxed);
    return result;
}

void CmmhHelperLoadPrefetcher::stop()
{
    {
        std::lock_guard<std::mutex> guard(_mutex);
        if (_stopping)
            return;
        _stopping = true;
    }
    _work_available.notify_all();
    for (auto &worker : _workers)
    {
        if (worker.joinable())
            worker.join();
    }
    _workers.clear();
}

} // namespace diskann
