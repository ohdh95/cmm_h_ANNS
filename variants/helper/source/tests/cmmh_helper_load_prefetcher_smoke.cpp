// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_helper_load_prefetcher.h"

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace
{
void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}

bool rejected(const diskann::CmmhHelperLoadConfig &config)
{
    try
    {
        diskann::validate_cmmh_helper_load_config(config);
    }
    catch (const std::invalid_argument &)
    {
        return true;
    }
    return false;
}
} // namespace

int main()
{
    diskann::validate_cmmh_helper_load_config({false, 0, 0, 0});
    diskann::validate_cmmh_helper_load_config({true, 2, 8, 4});
    require(rejected({false, 1, 0, 0}), "disabled helper accepted a worker");
    require(rejected({true, 0, 8, 4}), "enabled helper accepted zero workers");
    require(rejected({true, 2, 0, 4}), "enabled helper accepted an empty queue");
    require(rejected({true, 2, 8, 0}), "enabled helper accepted zero lookahead");
    require(rejected({true, 2, 8, 9}), "helper accepted lookahead larger than queue depth");

    constexpr size_t pages = 8;
    alignas(diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES)
        std::array<uint8_t, pages * diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES>
            backing{};
    for (size_t page = 0; page < pages; ++page)
        backing[page * diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES] = static_cast<uint8_t>(page + 1);

    diskann::CmmhHelperLoadPrefetcher helper({true, 2, 8, 4});
    for (size_t repeat = 0; repeat < 4096; ++repeat)
    {
        const size_t page = repeat % pages;
        helper.submit(backing.data() + page * diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES + 137);
    }
    helper.wait_idle();
    auto metrics = helper.metrics();
    require(metrics.submitted == 4096, "submission count mismatch");
    require(metrics.submitted == metrics.enqueued + metrics.deduplicated + metrics.queue_full +
                                     metrics.enqueue_failures + metrics.rejected_stopping,
            "submission classification is not conserved");
    require(metrics.enqueue_failures == 0, "helper queue allocation failed in smoke test");
    require(metrics.enqueued == metrics.processed, "idle queue retained unprocessed loads");
    require(metrics.bytes_touched == metrics.processed, "one-byte load accounting mismatch");
    require(metrics.queue_high_watermark <= 8, "bounded queue exceeded capacity");
    require(metrics.active_workers_peak <= 2, "active workers exceeded configured count");

    helper.reset_metrics();
    metrics = helper.metrics();
    require(metrics.submitted == 0 && metrics.enqueued == 0 && metrics.processed == 0, "idle metric reset failed");

    for (size_t page = 0; page < pages; ++page)
        helper.submit(backing.data() + page * diskann::CmmhHelperLoadPrefetcher::PAGE_BYTES);
    helper.wait_idle();
    metrics = helper.metrics();
    require(metrics.submitted == pages && metrics.enqueued == pages && metrics.processed == pages,
            "one request per page was not fully processed");

    helper.stop();
    helper.submit(backing.data());
    metrics = helper.metrics();
    require(metrics.rejected_stopping == 1, "post-stop submission was not rejected and recorded");
    return 0;
}
